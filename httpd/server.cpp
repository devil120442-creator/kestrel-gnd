#include "httpd/server.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "base/time_util.h"
#include "dvr/dvr_library.hpp"
#include "httpd/cors.hpp"

namespace httpd {

namespace {

// A client that has not sent its whole request this long after connecting,
// or whose reply has not moved for kStallUs, is given up: sixteen silent
// sockets took every slot for good. (A held one - the VRX Pro's live view -
// is its Extension's to give up.)
constexpr uint64_t kRequestUs = 10000000;
constexpr uint64_t kStallUs   = 60000000;

using dvr_lib::ends_with;
using dvr_lib::safe_name;

void set_nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

void queue(Conn& c, const std::string& r) {
    c.out.insert(c.out.end(), r.begin(), r.end());
    c.close_after = true;
}

// One of SYSTEM > Debug's logs on the card, as base/sd_log.cpp names them
// (fpvOS_YYYYMMDD_HHMMSS[_k].log), or its radio frames (the same, .frames.csv:
// base/frame_log.hpp). A plain file name of the recordings' folder.
bool log_name(const std::string& n) {
    return safe_name(n) && n.compare(0, 6, "fpvOS_") == 0 && n.size() > 10 &&
           (ends_with(n, ".log") || ends_with(n, ".frames.csv"));
}

// A log's number, from the line it starts with ("sd-log: log #N on this
// card": 0, one from before they were numbered). The order the logs were
// made in: the clock reads 2017 or 1970 after a boot on some receivers.
unsigned log_number(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char head[64];
    const ssize_t n = read(fd, head, sizeof head - 1);
    close(fd);
    if (n <= 0) return 0;
    head[n] = 0;
    unsigned v = 0;
    return sscanf(head, "sd-log: log #%u", &v) == 1 ? v : 0;
}

// Whether the recordings' folder is on a card, and its room: a block
// device's filesystem (a major number: not tmpfs, not overlay) that is not
// the root's - the VRX Pro's DVR partition (/media/dvr, the folder on the
// root's partition when it is missing), the AR9311s' SD card (a folder in
// it, /mnt/sd/fpvos/recordings, beside a RAM root; /run/... with none).
bool on_card(const std::string& dir, struct statvfs* vs) {
    struct stat ds, rs;
    return stat(dir.c_str(), &ds) == 0 && stat("/", &rs) == 0 &&
           major(ds.st_dev) != 0 && ds.st_dev != rs.st_dev && statvfs(dir.c_str(), vs) == 0;
}

// The sender: file bodies, from the page cache to their sockets (sendfile),
// on a thread of its own below the receiver's work. A transfer is handed
// over with its headers sent; the sender owns both its descriptors from then
// on and closes them when it is done, given up or stopped.
class Sender {
    public:
        bool start(size_t ahead, int budget, int floor, const char* name);
        void stop();
        bool running() const { return th_.joinable(); }
        // Transfers held (the poll thread's cap on clients counts them).
        int count() const { return count_.load(); }
        void add(int sock, int file, uint64_t off, uint64_t left);

    private:
        struct Job {
            int sock, file;
            uint64_t off, left;       // where the body is in the file, and what is still to go
            uint64_t ahead_to;        // asked of the card up to here (POSIX_FADV_WILLNEED)
            uint64_t let_go;          // let go of the cache up to here (POSIX_FADV_DONTNEED)
            uint64_t moved_us;
            bool copy;                // sendfile() refused: read and sent
        };
        static constexpr size_t kSlice = 256u << 10;   // a sendfile() call's bytes
        static constexpr int kSlices = 4;               // a transfer's turn, then the next one's
        void loop();
        void push(Job& j, std::vector<char>& buf);
        static void finish(Job& j);
        void share(std::vector<Job>& jobs);

        std::mutex m_;
        std::vector<Job> incoming_;   // guarded by m_
        std::atomic<int> count_{0};
        std::atomic<bool> run_{false};
        int wake_fd_ = -1;
        size_t ahead_ = 0;
        int budget_ = 0, floor_ = 0;
        char name_[16] = {};
        std::thread th_;
};

bool Sender::start(size_t ahead, int budget, int floor, const char* name) {
    if (!ahead || running()) return running();
    ahead_ = ahead;
    budget_ = budget;
    floor_ = floor;
    snprintf(name_, sizeof(name_), "%.10s-send", name);
    wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd_ < 0) return false;
    run_ = true;
    th_ = std::thread([this] { loop(); });
    return true;
}

void Sender::stop() {
    if (!running()) return;
    run_ = false;
    uint64_t one = 1;
    if (write(wake_fd_, &one, sizeof(one)) < 0) {}
    th_.join();
    {
        std::lock_guard<std::mutex> lk(m_);
        for (Job& j : incoming_) finish(j);
        incoming_.clear();
    }
    count_ = 0;
    close(wake_fd_);
    wake_fd_ = -1;
}

void Sender::add(int sock, int file, uint64_t off, uint64_t left) {
    {
        std::lock_guard<std::mutex> lk(m_);
        incoming_.push_back({sock, file, off, left, off, off & ~uint64_t(4095), get_time_us(), false});
    }
    count_++;
    uint64_t one = 1;
    if (write(wake_fd_, &one, sizeof(one)) < 0) {}
}

void Sender::finish(Job& j) {
    if (j.file >= 0) close(j.file);
    if (j.sock >= 0) close(j.sock);
    j.file = j.sock = -1;
}

void Sender::loop() {
    pthread_setname_np(pthread_self(), name_);
    // Below the receiver's work: the CPU's nice 10, and the card's lowest
    // best-effort I/O priority (IOPRIO_CLASS_BE 7; mq-deadline serves the
    // recording's writes first). Not the idle class: a recording writes all
    // the time, and a transfer that stops for seconds is asked again.
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, (2 << 13) | 7);
    std::vector<Job> jobs;
    std::vector<pollfd> pf;
    std::vector<char> buf;            // sendfile() refused only: a read's bytes
    while (run_) {
        {
            std::lock_guard<std::mutex> lk(m_);
            if (!incoming_.empty()) {
                jobs.insert(jobs.end(), incoming_.begin(), incoming_.end());
                incoming_.clear();
                share(jobs);
            }
        }
        size_t before = jobs.size();
        pf.clear();
        pf.push_back({wake_fd_, POLLIN, 0});
        for (const Job& j : jobs) pf.push_back({j.sock, POLLOUT, 0});
        if (poll(pf.data(), pf.size(), 500) < 0 && errno != EINTR) break;
        if (pf[0].revents & POLLIN) {
            uint64_t n;
            if (read(wake_fd_, &n, sizeof(n)) < 0) {}
        }
        const uint64_t now = get_time_us();
        for (size_t i = 0; i < jobs.size(); i++) {
            Job& j = jobs[i];
            const short re = pf[i + 1].revents;
            if (re & (POLLERR | POLLHUP | POLLNVAL)) finish(j);
            else if (re & POLLOUT) push(j, buf);
            else if (now - j.moved_us >= kStallUs) finish(j);   // a reply nobody reads
        }
        for (size_t i = 0; i < jobs.size();) {
            if (jobs[i].sock < 0) { jobs.erase(jobs.begin() + (long)i); count_--; }
            else i++;
        }
        if (jobs.size() != before && !jobs.empty()) share(jobs);
    }
    for (Job& j : jobs) finish(j);
}

// The transfers' kernel send buffers, budget_ shared out: one transfer alone
// gets it all (the USB network's round trip grows to some 20 ms under load,
// and a 256 KiB buffer then holds one connection to a few MB/s), several
// split it (they fill the link between them), never under floor_. What a
// sendfile() over a network adapter without scatter-gather holds is copied,
// so the budget is real memory on the 137 MiB units. 0: as the socket was.
void Sender::share(std::vector<Job>& jobs) {
    if (budget_ <= 0) return;
    const int each = std::max(floor_, budget_ / (int)jobs.size());
    for (const Job& j : jobs) setsockopt(j.sock, SOL_SOCKET, SO_SNDBUF, &each, sizeof(each));
}

void Sender::push(Job& j, std::vector<char>& buf) {
    for (int k = 0; k < kSlices && j.left; k++) {
        // The card asked for what comes next, ahead_ at a time, before it is
        // wanted: the transfer then waits on it seldom (readahead alone is
        // 128 KiB on the AR9311s' card).
        const uint64_t end = j.off + j.left;
        if (j.ahead_to < end && j.ahead_to - j.off < ahead_ / 2) {
            const uint64_t to = std::min<uint64_t>(end, j.off + ahead_);
            posix_fadvise(j.file, (off_t)j.ahead_to, (off_t)(to - j.ahead_to), POSIX_FADV_WILLNEED);
            j.ahead_to = to;
        }
        const size_t want = (size_t)std::min<uint64_t>(kSlice, j.left);
        ssize_t n;
        if (!j.copy) {
            off_t at = (off_t)j.off;
            n = sendfile(j.sock, j.file, &at, want);
            if (n < 0 && (errno == EINVAL || errno == ENOSYS)) { j.copy = true; k--; continue; }
        } else {
            // A filesystem without sendfile(): read and sent, a slice at a
            // time; what the socket did not take is read again next turn.
            buf.resize(kSlice);
            const ssize_t r = pread(j.file, buf.data(), want, (off_t)j.off);
            n = r <= 0 ? (r == 0 ? 0 : -1) : send(j.sock, buf.data(), (size_t)r, MSG_NOSIGNAL | MSG_DONTWAIT);
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        if (n <= 0) { finish(j); return; }      // gone, or the file cut short under it
        j.off += (uint64_t)n;
        j.left -= (uint64_t)n;
        j.moved_us = get_time_us();
        // What was sent, let go of (whole pages behind it): a copy of a
        // gigabyte would otherwise push the receiver's own pages out.
        const uint64_t page = j.off & ~uint64_t(4095);
        if (page - j.let_go >= (1u << 20) || !j.left) {
            posix_fadvise(j.file, (off_t)j.let_go, (off_t)((j.left ? page : j.off) - j.let_go), POSIX_FADV_DONTNEED);
            j.let_go = page;
        }
        if ((size_t)n < want) return;            // the socket is full: its next POLLOUT
    }
    if (!j.left) finish(j);
}

} // namespace

void Conn::close_now() {
    if (fd >= 0) close(fd);
    fd = -1;
}

std::string reply(const char* status, const char* type, const std::string& body, const std::string& extra) {
    return std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
           "\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nCache-Control: no-store\r\n" + extra + "Connection: close\r\n\r\n" + body;
}

void send_reply(Conn& c, const char* status, const char* type, const std::string& body, const std::string& extra) {
    queue(c, reply(status, type, body, extra));
}

void serve_file(Conn& c, const Request& rq, const std::string& path, const char* type,
                const std::string& extra, const std::string& cors) {
    auto fail = [&](const char* status) {
        queue(c, std::string("HTTP/1.1 ") + status + "\r\n" + cors +
                 "Content-Length: 0\r\nConnection: close\r\n\r\n");
    };
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        fail("404 Not Found");
        return;
    }
    const uint64_t size = (uint64_t)st.st_size;
    uint64_t first = 0, last = size ? size - 1 : 0;
    bool partial = false;
    // Header names are case-insensitive; find "range: bytes=" on a lowered copy.
    static const char kRange[] = "\r\nrange: bytes=";
    const std::string& req = rq.raw;
    std::string low = req;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return (char)tolower(ch); });
    const size_t rh = low.find(kRange);
    if (rh != std::string::npos && size) {
        const char* p = req.c_str() + rh + sizeof(kRange) - 1;
        char* e;
        if (*p == '-') {                                  // bytes=-N: the last N
            const uint64_t n = strtoull(p + 1, &e, 10);
            first = n >= size ? 0 : size - n;
        } else {
            first = strtoull(p, &e, 10);
            if (*e == '-' && isdigit((unsigned char)e[1])) last = std::min<uint64_t>(strtoull(e + 1, nullptr, 10), size - 1);
        }
        if (first > last || first >= size) {
            close(fd);
            queue(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */" + std::to_string(size) +
                     "\r\n" + cors + "Content-Length: 0\r\nConnection: close\r\n\r\n");
            return;
        }
        partial = true;
    }
    const uint64_t len = size ? last - first + 1 : 0;
    std::string h = partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
    h += std::string("Content-Type: ") + type + "\r\nContent-Length: " + std::to_string(len) +
         "\r\nAccept-Ranges: bytes\r\n";
    if (partial)
        h += "Content-Range: bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" +
             std::to_string(size) + "\r\n";
    h += extra + cors + "Connection: close\r\n\r\n";
    queue(c, h);
    if (rq.method == "HEAD" || len == 0) { close(fd); return; }
    lseek(fd, (off_t)first, SEEK_SET);
    c.file_fd = fd;
    c.file_left = len;
}

// ---- the server -----------------------------------------------------------------

struct Server::Impl {
    int listen_fd = -1;
    int wake_fd = -1;
    int port = 0;
    pthread_t tid = 0;
    std::atomic<bool> run{false};
    Dvr dvr;
    Extension* ext = nullptr;
    Options opt;

    std::vector<Conn*> clients;    // server thread only
    uint64_t next_id = 0;          // server thread: the last client's id
    Sender sender;                 // file bodies, once their headers are sent

    // What touches the card - a recording deleted, the recordings listed
    // with their lengths - is done on a thread of its own: on this one every
    // client (the VRX Pro's live view too) stood still while the card was
    // busy. Its replies come back to the server thread (done, then a wake).
    // cors: cors.hpp's headers for the reply (the client's Origin is not the
    // worker's to read).
    enum What { kList, kDelete, kLogs };
    struct Job { uint64_t client; What what; std::string name; std::string cors; };
    struct Done { uint64_t client; std::string reply; };
    std::mutex jm;                 // guards jobs, done, jstop
    std::condition_variable jcv;
    std::deque<Job> jobs;
    std::deque<Done> done;
    bool jstop = false;
    std::thread worker;

    void loop();
    void work();
    void accept_one();
    void on_readable(Conn* c);
    void on_request(Conn* c, const Request& r);
    void submit(Conn* c, What what, const std::string& name, const std::string& cors);
    std::string recordings_json();
    std::string logs_json();
    void flush(Conn* c);
    void drop(Conn* c);
    std::string active() const { return dvr.active ? dvr.active() : std::string(); }
    void wake() { uint64_t one = 1; if (write(wake_fd, &one, sizeof(one)) < 0) {} }
};

Server::Server() {}
Server::~Server() { stop(); }
bool Server::running() const { return impl_ != nullptr; }
int Server::port() const { return impl_ ? impl_->port : 0; }
void Server::wake() { if (impl_) impl_->wake(); }

bool Server::start(int port, Dvr dvr, Extension* ext, Options opt) {
    if (impl_) return true;
    Impl* d = new Impl();
    d->dvr = std::move(dvr);
    d->ext = ext;
    d->opt = opt;
    d->port = port;
    d->listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(d->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (d->listen_fd < 0 || bind(d->listen_fd, (sockaddr*)&a, sizeof(a)) < 0 ||
        listen(d->listen_fd, 8) < 0) {
        printf("%s: cannot listen on port %d: %s\n", opt.name, port, strerror(errno));
        if (d->listen_fd >= 0) close(d->listen_fd);
        delete d;
        return false;
    }
    set_nonblock(d->listen_fd);
    d->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    d->run = true;
    impl_ = d;
    d->sender.start(opt.read_ahead, opt.send_budget, opt.sndbuf, opt.name);
    d->worker = std::thread([d] {
        char n[16];
        snprintf(n, sizeof(n), "%.11s-io", d->opt.name);
        pthread_setname_np(pthread_self(), n);
        d->work();
    });
    pthread_create(&d->tid, nullptr, [](void* p) -> void* {
        Impl* i = static_cast<Impl*>(p);
        char n[16];
        snprintf(n, sizeof(n), "%.15s", i->opt.name);
        pthread_setname_np(pthread_self(), n);
        i->loop();
        return nullptr;
    }, d);
    printf("%s: serving the recordings in %s on port %d\n", opt.name, dvr_lib::dir().c_str(), port);
    return true;
}

void Server::stop() {
    Impl* d = impl_;
    if (!d) return;
    d->run = false;
    d->wake();
    pthread_join(d->tid, nullptr);
    {
        std::lock_guard<std::mutex> lk(d->jm);
        d->jstop = true;
    }
    d->jcv.notify_one();
    d->worker.join();
    d->sender.stop();
    for (Conn* c : d->clients) d->drop(c);
    d->clients.clear();
    close(d->listen_fd);
    close(d->wake_fd);
    impl_ = nullptr;
    delete d;
}

void Server::Impl::loop() {
    std::vector<pollfd> pf;
    while (run) {
        // Top up the file bodies being served: a chunk at a time, only once
        // the last one has mostly gone, so a large recording never sits in RAM.
        // (With a sender, a body is its, once the headers are sent.)
        const bool send_off = sender.running();
        for (Conn* c : clients) {
            if (c->fd < 0 || c->file_fd < 0 || c->pending() >= opt.file_chunk) continue;
            if (send_off && !c->held) continue;
            const size_t want = (size_t)std::min<uint64_t>(opt.file_chunk, c->file_left);
            const size_t at = c->out.size();
            c->out.resize(at + want);
            const ssize_t n = read(c->file_fd, c->out.data() + at, want);
            if (n <= 0) { c->out.resize(at); close(c->file_fd); c->file_fd = -1; c->close_now(); continue; }
            c->out.resize(at + (size_t)n);
            c->file_left -= (uint64_t)n;
            if (!c->file_left) { close(c->file_fd); c->file_fd = -1; }
        }
        pf.clear();
        pf.push_back({listen_fd, POLLIN, 0});
        pf.push_back({wake_fd, POLLIN, 0});
        for (Conn* c : clients) {
            short ev = POLLIN;
            if (c->pending()) ev |= POLLOUT;
            pf.push_back({c->fd, ev, 0});
        }
        if (poll(pf.data(), pf.size(), 500) < 0 && errno != EINTR) break;

        if (pf[1].revents & POLLIN) {
            uint64_t n;
            if (read(wake_fd, &n, sizeof(n)) < 0) {}
        }

        // The worker's replies, to their clients (one gone meanwhile: dropped).
        {
            std::deque<Done> ds;
            {
                std::lock_guard<std::mutex> lk(jm);
                ds.swap(done);
            }
            for (const Done& r : ds)
                for (Conn* c : clients)
                    if (c->id == r.client && c->fd >= 0) {
                        queue(*c, r.reply);
                        c->waiting = false;
                        c->moved_us = get_time_us();
                    }
        }

        if (ext) ext->before_io(clients);

        // Socket events. Indices 2.. match `clients` as it was when polled.
        // A client is finished once its fd is closed (-1); every path that
        // gives up on one closes it, and the sweep below removes it once.
        for (size_t i = 0; i < clients.size() && i + 2 < pf.size(); i++) {
            Conn* c = clients[i];
            const short re = pf[i + 2].revents;
            if (c->fd < 0) continue;
            if (re & (POLLERR | POLLHUP | POLLNVAL)) { c->close_now(); continue; }
            if (re & POLLIN) on_readable(c);
        }
        for (Conn* c : clients) {
            if (c->fd < 0) continue;
            if (c->pending()) flush(c);
            if (c->fd < 0) continue;
            if (send_off && !c->held && c->file_fd >= 0 && !c->pending()) {
                // Its headers sent: the body is the sender's, both
                // descriptors with it (swept from here, not closed).
                const off_t at = lseek(c->file_fd, 0, SEEK_CUR);
                sender.add(c->fd, c->file_fd, at < 0 ? 0 : (uint64_t)at, c->file_left);
                c->fd = c->file_fd = -1;
                continue;
            }
            if (c->close_after && !c->pending() && c->file_fd < 0) {
                c->close_now();
            } else if (!c->held && !c->waiting &&
                       (c->close_after ? get_time_us() - c->moved_us >= kStallUs
                                       : get_time_us() - c->since_us >= kRequestUs)) {
                c->close_now();     // no request, or a reply nobody reads
            }
        }
        for (size_t i = 0; i < clients.size();) {
            if (clients[i]->fd < 0) { drop(clients[i]); clients.erase(clients.begin() + i); }
            else i++;
        }
        if (ext) ext->after_io(clients);

        if (pf[0].revents & POLLIN) accept_one();
    }
}

void Server::Impl::accept_one() {
    int fd = accept4(listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) return;
    if ((int)clients.size() + sender.count() >= opt.max_clients) { close(fd); return; }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (opt.sndbuf > 0) setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &opt.sndbuf, sizeof(opt.sndbuf));
    Conn* c = new Conn();
    c->fd = fd;
    c->id = ++next_id;
    c->since_us = c->moved_us = get_time_us();
    clients.push_back(c);
}

void Server::Impl::on_readable(Conn* c) {
    char buf[2048];
    ssize_t n = recv(c->fd, buf, sizeof(buf), 0);
    if (n <= 0) {
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) c->close_now();
        return;
    }
    if (c->held || c->close_after || c->waiting) return;   // already answered (or being); ignore
    c->in.append(buf, (size_t)n);
    if (c->in.size() > 8192) { c->close_now(); return; }
    if (c->in.find("\r\n\r\n") == std::string::npos) return;
    // "GET /path HTTP/1.1"
    Request r;
    r.path = "/";
    const size_t sp1 = c->in.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? std::string::npos : c->in.find(' ', sp1 + 1);
    if (sp1 != std::string::npos && sp2 != std::string::npos) r.path = c->in.substr(sp1 + 1, sp2 - sp1 - 1);
    const size_t qm = r.path.find('?');
    if (qm != std::string::npos) { r.query = r.path.substr(qm + 1); r.path.resize(qm); }
    r.method = c->in.substr(0, sp1 == std::string::npos ? 0 : sp1);
    r.raw = c->in;
    on_request(c, r);
}

void Server::Impl::on_request(Conn* c, const Request& r) {
    const std::string& method = r.method;
    const std::string& path = r.path;
    // The recordings' replies, errors too, carry cors.hpp's headers: the
    // fpvOS Companion reads them from its own origin.
    const bool dvr_path = path == "/api/recordings" || path.compare(0, 5, "/dvr/") == 0;
    // Debug's logs, for the Companion's Save logs: read the same way.
    const bool log_path = path == "/api/logs" || path.compare(0, 6, "/logs/") == 0;
    // And the picture of the screen.
    const bool shot_path = path == "/api/screenshot";
    const std::string cors = dvr_path || log_path || shot_path ? web_cors::reply_headers(r.raw) : std::string();
    auto answer = [&](const char* status, const char* type, const std::string& body) {
        send_reply(*c, status, type, body, cors);
    };

    if (dvr_path && method == "OPTIONS") {
        queue(*c, web_cors::preflight(r.raw, path == "/api/recordings" ? "GET, HEAD" : "GET, HEAD, DELETE"));
    } else if ((log_path || shot_path) && method == "OPTIONS") {
        queue(*c, web_cors::preflight(r.raw, "GET, HEAD"));
    } else if (shot_path) {
        // The picture `t` names: asked for by its first request, made on the
        // box's own threads, handed out from memory once made.
        if (!dvr.screenshot || method != "GET") {
            answer("404 Not Found", "text/plain", "no screenshot on this receiver\n");
            return;
        }
        std::string id;
        for (size_t at = 0; at <= r.query.size();) {
            size_t end = r.query.find('&', at);
            if (end == std::string::npos) end = r.query.size();
            if (r.query.compare(at, 2, "t=") == 0) id = r.query.substr(at + 2, end - at - 2);
            at = end + 1;
        }
        if (!shot::Shots::valid_id(id)) {
            answer("400 Bad Request", "text/plain", "t: 1 to 32 letters, digits, - or _\n");
            return;
        }
        const shot::Reply got = dvr.screenshot(id);
        switch (got.kind) {
        case shot::Reply::ready:
            send_reply(*c, "200 OK", "image/jpeg", std::string(got.jpeg->begin(), got.jpeg->end()), cors);
            break;
        case shot::Reply::making:
            send_reply(*c, "202 Accepted", "text/plain", "making it\n", "Retry-After: 1\r\n" + cors);
            break;
        case shot::Reply::busy:
            send_reply(*c, "503 Service Unavailable", "text/plain", "another picture is being made\n", "Retry-After: 2\r\n" + cors);
            break;
        default:
            answer("500 Internal Server Error", "text/plain", got.why + "\n");
        }
    } else if (path == "/api/logs") {
        submit(c, Impl::kLogs, "", cors);      // the worker's: it reads the card
    } else if (log_path) {
        // One of Debug's logs, or its radio frames: those names only, read
        // only. The one being written is handed out as far as it is on the
        // card (it only grows; /api/logs put what was printed there first).
        const std::string name = path.substr(6);
        if (!log_name(name) || (method != "GET" && method != "HEAD")) {
            answer("404 Not Found", "text/plain", "not found\n");
            return;
        }
        std::string extra;
        if (r.query.find("dl=1") != std::string::npos)
            extra = "Content-Disposition: attachment; filename=\"" + name + "\"\r\n";
        serve_file(*c, r, dvr_lib::dir() + "/" + name,
                   ends_with(name, ".csv") ? "text/csv; charset=utf-8" : "text/plain; charset=utf-8", extra, cors);
    } else if (path == "/api/recordings") {
        submit(c, Impl::kList, "", cors);      // the worker's: it reads every recording's length
    } else if (path.compare(0, 5, "/dvr/") == 0) {
        const std::string name = path.substr(5);
        // Recordings only, the names the gallery lists, and each one's HUD
        // data, <recording>.telemetry.jsonl (GET and HEAD: the fpvOS
        // Companion burns the HUD in from it). The folder also holds the SD
        // logs and the radio's frame logs.
        static const char kSidecar[] = ".telemetry.jsonl";
        const bool sidecar = ends_with(name, kSidecar);
        const std::string video = sidecar ? name.substr(0, name.size() - (sizeof(kSidecar) - 1)) : name;
        if (!safe_name(name) || !(ends_with(video, ".mp4") || ends_with(video, ".h265")) ||
            (sidecar && method != "GET" && method != "HEAD")) {
            answer("404 Not Found", "text/plain", "not found\n");
            return;
        }
        // A recording still being written has no moov yet: not playable, and
        // not something to hand out half-done - its HUD data neither.
        if (video == active()) {
            answer("409 Conflict", "text/plain", "still recording\n");
            return;
        }
        if (method == "DELETE") {
            // This server's own page, or the fpvOS Companion (cors.hpp).
            if (!web_cors::may_delete(r.raw)) {
                answer("403 Forbidden", "text/plain", "not from this page\n");
                return;
            }
            // On the worker: the card is synced after it. The one being
            // written was refused just above, and is again on the worker.
            submit(c, Impl::kDelete, name, cors);
            return;
        }
        std::string extra;
        if (r.query.find("dl=1") != std::string::npos)
            extra = "Content-Disposition: attachment; filename=\"" + name + "\"\r\n";
        serve_file(*c, r, dvr_lib::dir() + "/" + name,
                   sidecar ? "application/x-ndjson"
                           : ends_with(name, ".mp4") ? "video/mp4" : "application/octet-stream",
                   extra, cors);
    } else if (path.compare(0, 7, "/thumb/") == 0) {
        // The gallery's picture of a recording, as the box made it: the VRX
        // Pro on asking (dvr.make_thumbnail, then 202 until it is there), an
        // AR9311 while it recorded (none: 404).
        const std::string name = path.substr(7);
        const std::string thumb = dvr_lib::thumb_path(name);
        struct stat rs, ts;
        const bool have = stat(thumb.c_str(), &ts) == 0 && S_ISREG(ts.st_mode) && ts.st_size > 0;
        if (!safe_name(name) || !ends_with(name, ".mp4") || name == active() ||
            stat((dvr_lib::dir() + "/" + name).c_str(), &rs) != 0) {
            answer("404 Not Found", "text/plain", "no thumbnail\n");
        } else if (have && (!dvr.make_thumbnail || ts.st_mtime >= rs.st_mtime)) {
            serve_file(*c, r, thumb, "image/jpeg", "Cache-Control: max-age=3600\r\n");
        } else if (dvr.make_thumbnail) {
            // Not made yet: ask for it, and tell the page to come back.
            dvr.make_thumbnail(name);
            queue(*c, "HTTP/1.1 202 Accepted\r\nRetry-After: 1\r\nContent-Length: 0\r\n"
                      "Cache-Control: no-store\r\nConnection: close\r\n\r\n");
        } else {
            answer("404 Not Found", "text/plain", "no thumbnail\n");
        }
    } else if (!ext || !ext->on_request(*c, r)) {
        answer("404 Not Found", "text/plain", "not found\n");
    }
}

void Server::Impl::submit(Conn* c, What what, const std::string& name, const std::string& cors) {
    c->waiting = true;
    {
        std::lock_guard<std::mutex> lk(jm);
        jobs.push_back({c->id, what, name, cors});
    }
    jcv.notify_one();
}

// The worker: one job at a time (a client has one at most), its reply handed
// back with a wake.
void Server::Impl::work() {
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lk(jm);
            jcv.wait(lk, [this] { return jstop || !jobs.empty(); });
            if (jstop) return;
            j = std::move(jobs.front());
            jobs.pop_front();
        }
        std::string r;
        if (j.what == kList) {
            r = reply("200 OK", "application/json", recordings_json(), j.cors);
        } else if (j.what == kLogs) {
            r = reply("200 OK", "application/json", logs_json(), j.cors);
        } else {
            // dvr_lib's delete, the goggle gallery's: the recording, its
            // thumbnail and HUD data, then the recordings' partition synced -
            // not the whole system (sync(), the live recording's backlog with it).
            const int e = dvr_lib::delete_recording(j.name, active());
            if (e == 0) {
                printf("%s: deleted recording %s\n", opt.name, j.name.c_str());
                r = reply("200 OK", "application/json", "{\"deleted\":\"" + j.name + "\"}", j.cors);
            } else if (e == EBUSY) {
                r = reply("409 Conflict", "text/plain", "still recording\n", j.cors);
            } else if (e == EINVAL || e == ENOENT) {
                r = reply("404 Not Found", "text/plain", "not found\n", j.cors);
            } else {
                r = reply("500 Internal Server Error", "text/plain", std::string(strerror(e)) + "\n", j.cors);
            }
        }
        {
            std::lock_guard<std::mutex> lk(jm);
            done.push_back({j.client, std::move(r)});
        }
        wake();
    }
}

// The DVR folder, newest first. Only names the server would also serve. On
// the worker (it reads every recording's length).
std::string Server::Impl::recordings_json() {
    using Rec = dvr_lib::Recording;
    using dvr_lib::thumb_dir;
    using dvr_lib::thumb_path;
    std::vector<Rec> recs = dvr_lib::list_recordings();
    const std::string dir = dvr_lib::dir();
    // Thumbnails of recordings that are gone (deleted on the goggle, or by the
    // DVR's own low-space purge) go with them.
    if (DIR* d = opendir(thumb_dir().c_str())) {
        while (dirent* e = readdir(d)) {
            std::string t = e->d_name;
            if (!ends_with(t, ".jpg")) continue;
            // One being made (<name>.jpg.tmp.jpg) is ffmpeg's until renamed:
            // it goes only with its recording - it was deleted mid-write.
            const std::string rec = ends_with(t, ".jpg.tmp.jpg") ? t.substr(0, t.size() - 12)
                                                                 : t.substr(0, t.size() - 4);
            if (!std::any_of(recs.begin(), recs.end(), [&](const Rec& r) { return r.name == rec; }))
                unlink((thumb_dir() + "/" + t).c_str());
        }
        closedir(d);
    }
    const std::string act = active();
    // The card's room, bytes: free (what recordings can still take) and total.
    // "card": false, both 0, where the DVR folder is on no card (on_card) -
    // statvfs would give the system's own room.
    struct statvfs vs;
    const bool card = on_card(dir, &vs);
    char room[128];
    snprintf(room, sizeof(room), "{\"card\":%s,\"free\":%llu,\"total\":%llu,",
             card ? "true" : "false",
             card ? (unsigned long long)vs.f_bavail * vs.f_frsize : 0ULL,
             card ? (unsigned long long)vs.f_blocks * vs.f_frsize : 0ULL);
    std::string j = std::string(room) + "\"recordings\":[";
    for (size_t i = 0; i < recs.size(); i++) {
        const Rec& r = recs[i];
        const bool rec = (r.name == act);
        const bool mp4 = ends_with(r.name, ".mp4");
        const double dur = (mp4 && !rec) ? dvr_lib::mp4_duration(dir + "/" + r.name) : -1;
        // Missing thumbnails are queued now, while the page is still laying
        // out, not one by one as each image asks.
        struct stat ts;
        if (dvr.make_thumbnail && mp4 && !rec && dur > 0 &&
            (stat(thumb_path(r.name).c_str(), &ts) != 0 || ts.st_mtime < r.mtime))
            dvr.make_thumbnail(r.name);
        // Its HUD data's size (0: none, or still being written with it),
        // fetched as /dvr/<name>.telemetry.jsonl.
        struct stat ss;
        const uint64_t tel = (!rec && stat(dvr_lib::telemetry_path(dir + "/" + r.name).c_str(), &ss) == 0 &&
                              S_ISREG(ss.st_mode)) ? (uint64_t)ss.st_size : 0;
        char num[128];
        snprintf(num, sizeof(num), ",\"size\":%llu,\"mtime\":%lld,\"duration\":%.1f,\"telemetry\":%llu",
                 (unsigned long long)r.size, (long long)r.mtime, dur, (unsigned long long)tel);
        j += std::string(i ? "," : "") + "{\"name\":\"" + r.name + "\"" + num +
             ",\"recording\":" + (rec ? "true" : "false") +
             ",\"playable\":" + ((mp4 && !rec && dur > 0) ? "true" : "false") + "}";
    }
    return j + "]}";
}

// SYSTEM > Debug's logs in the DVR folder, newest first (by number, as the
// receiver keeps them: see log_number): {"card", "debug", "logs": [{"name",
// "size", "mtime", "number", "current", "frames"}]}. "debug": Debug is on;
// "current": the log being written now; "frames": the size of its radio
// frames, fetched as /logs/<name less .log>.frames.csv (0: none). "card":
// false where the folder is on no card: Debug's log is then in RAM only, and
// none is listed. On the worker: it reads the card, after what was printed
// so far is put there.
std::string Server::Impl::logs_json() {
    if (dvr.sync_log) dvr.sync_log();
    const std::string dir = dvr_lib::dir();
    const std::string now = dvr.log ? dvr.log() : std::string();
    struct statvfs vs;
    const bool card = on_card(dir, &vs);
    struct Log { unsigned number; std::string name; uint64_t size; int64_t mtime; uint64_t frames; };
    std::vector<Log> logs;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (!log_name(n) || !ends_with(n, ".log")) continue;
            const std::string path = dir + "/" + n;
            struct stat st, fs;
            if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
            const std::string frames = path.substr(0, path.size() - 4) + ".frames.csv";
            logs.push_back({log_number(path), n, (uint64_t)st.st_size, (int64_t)st.st_mtime,
                            stat(frames.c_str(), &fs) == 0 && S_ISREG(fs.st_mode) ? (uint64_t)fs.st_size : 0});
        }
        closedir(d);
    }
    std::sort(logs.begin(), logs.end(), [](const Log& a, const Log& b) {
        return a.number != b.number ? a.number > b.number : a.name > b.name;
    });
    std::string j = std::string("{\"card\":") + (card ? "true" : "false") +
                    ",\"debug\":" + (dvr.debug && dvr.debug() ? "true" : "false") + ",\"logs\":[";
    for (size_t i = 0; i < logs.size(); i++) {
        const Log& l = logs[i];
        char num[160];
        snprintf(num, sizeof(num), ",\"size\":%llu,\"mtime\":%lld,\"number\":%u,\"frames\":%llu",
                 (unsigned long long)l.size, (long long)l.mtime, l.number, (unsigned long long)l.frames);
        j += std::string(i ? "," : "") + "{\"name\":\"" + l.name + "\"" + num +
             ",\"current\":" + (!now.empty() && now == dir + "/" + l.name ? "true" : "false") + "}";
    }
    return j + "]}";
}

void Server::Impl::flush(Conn* c) {
    while (c->pending()) {
        ssize_t n = send(c->fd, c->out.data() + c->out_off, c->pending(), MSG_NOSIGNAL);
        if (n > 0) { c->out_off += (size_t)n; c->moved_us = get_time_us(); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        c->close_now();
        return;
    }
    // Reclaim the sent prefix now and then instead of on every send.
    if (c->out_off && (c->out_off == c->out.size() || c->out_off > (1u << 20))) {
        c->out.erase(c->out.begin(), c->out.begin() + (long)c->out_off);
        c->out_off = 0;
    }
}

void Server::Impl::drop(Conn* c) {
    if (ext) ext->on_drop(*c);
    if (c->file_fd >= 0) close(c->file_fd);
    if (c->fd >= 0) close(c->fd);
    delete c;
}

} // namespace httpd
