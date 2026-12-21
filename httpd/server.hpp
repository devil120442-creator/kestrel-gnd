#ifndef HTTPD_SERVER_HPP
#define HTTPD_SERVER_HPP

// Every receiver's small HTTP server, the VRX Pro's and the AR9311s' alike:
// its DVR recordings, for the fpvOS Companion (a web page that copies them
// over the receiver's USB network) and the VRX Pro's own page.
//
//   GET  /api/recordings          the DVR folder, newest first, and the card's room
//   GET  /dvr/<recording>         a recording, with byte ranges (HEAD too)
//   GET  /dvr/<recording>.telemetry.jsonl   its HUD data, the same way
//   DEL  /dvr/<recording>         delete it (and its thumbnail and HUD data)
//   GET  /thumb/<recording>       its gallery thumbnail, a JPEG
//   GET  /api/logs                SYSTEM > Debug's logs on the card (base/sd_log.hpp),
//                                 newest first: whether there is a card, whether
//                                 Debug is on, each log's size and number
//   GET  /logs/<log>              one of them, fpvOS_<date>_<time>.log, or its
//                                 radio frames, <the same>.frames.csv, with byte
//                                 ranges (HEAD too). Read only: nothing deletes
//                                 a log but the receiver's own thirty-log limit
//   GET  /api/screenshot?t=<id>   a picture of the screen, the video with the HUD
//                                 and the menus over it (dvr/screenshot.hpp): the
//                                 first asking makes it (202, ask again), then a
//                                 JPEG (200) for as long as the box keeps it; 503
//                                 while another is being made; 404 on a box
//                                 that makes none
//
// The logs and the picture are for a bug report: the Companion's Diagnostics
// puts them in one file. Only those two kinds of name, in the recordings' folder: nothing else
// of the card or of the system is handed out.
//
// CORS for the Companion's origins only (cors.hpp). What a box serves beside
// these (the VRX Pro's live view, its page: web/webstream.cpp) is an
// Extension's.
//
// One thread serves every client from poll(); what touches the card (the
// list with each recording's length, a delete) is done on a worker thread of
// its own. A file's body, once its headers are sent, goes to a sender thread
// of its own that sendfile()s it from the page cache straight to the socket,
// every transfer at once and none held in this process's memory: one request
// at the card's speed, below the receiver's work (nice 10, the card's lowest
// best-effort I/O priority), and the poll thread (the VRX Pro's live view)
// never waiting on the card for it. Where sendfile() is refused, or the
// sender has no thread, a file is read in chunks as its socket drains, never
// whole: a client holds at most about two chunks (Options::file_chunk).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dvr/screenshot.hpp"

namespace httpd {

// One client, the server's. An Extension may keep one open (`held`, a live
// stream) and write to `out`; anything of its own hangs off `state`.
struct Conn {
    struct State { virtual ~State() {} };

    int fd = -1;                    // -1: finished (swept at the end of the turn)
    uint64_t id = 0;                // for the worker's reply to find it
    bool waiting = false;           // its reply is the worker's to make
    bool held = false;              // kept open by an Extension: no request or stall timeouts
    bool close_after = false;       // one-shot reply: close once `out` is sent
    uint64_t since_us = 0;          // connected then
    uint64_t moved_us = 0;          // its reply last moved then (or it connected)
    std::string in;                 // request, until the blank line
    std::vector<uint8_t> out;       // bytes not yet sent
    size_t out_off = 0;
    int file_fd = -1;               // a file being served, read in chunks
    uint64_t file_left = 0;         // bytes of it still to read
    std::unique_ptr<State> state;   // an Extension's

    size_t pending() const { return out.size() - out_off; }
    void close_now();               // give up on it: closed, swept at the end of the turn
};

struct Request {
    std::string method, path, query;
    std::string raw;                // request line and headers, as read
};

// A whole one-shot reply. extra: more headers, each ending "\r\n".
std::string reply(const char* status, const char* type, const std::string& body,
                  const std::string& extra = "");
// It, queued on `c`, closed once sent.
void send_reply(Conn& c, const char* status, const char* type, const std::string& body,
                const std::string& extra = "");
// A file, with byte ranges (Safari will not play a video without them), read
// in chunks as the socket drains. extra and cors: more headers.
void serve_file(Conn& c, const Request& r, const std::string& path, const char* type,
                const std::string& extra = "", const std::string& cors = "");

// What a box serves beside the recordings. All on the server's thread.
class Extension {
    public:
        virtual ~Extension() {}
        // A request the server does not answer itself: true when answered (or
        // held open), false for a 404.
        virtual bool on_request(Conn& c, const Request& r) = 0;
        // Every turn of the loop, before the sockets are read and written:
        // what it has for its held clients goes into their `out`.
        virtual void before_io(std::vector<Conn*>&) {}
        // After they are written and the finished ones swept.
        virtual void after_io(std::vector<Conn*>&) {}
        // A client going (its fd may be closed already).
        virtual void on_drop(Conn&) {}
};

// The box's recordings: the folder is dvr_lib's (dvr_lib::set_dir).
struct Dvr {
    // The recording being written now, a file name ("" none): not handed out,
    // listed as "recording", not deleted. From the server's thread and its
    // worker's.
    std::function<std::string()> active;
    // Make a recording's thumbnail (dvr_lib::request_thumbnail on the VRX
    // Pro). Unset: thumbnails are served as the box made them, any missing
    // one a 404.
    std::function<void(const std::string&)> make_thumbnail;
    // SYSTEM > Debug's logs on the card, for /api/logs (base/sd_log.hpp):
    // whether Debug is on; the log being written now, its path ("" none);
    // and what was printed so far put on the card, before the list is made
    // (the worker's thread). Unset: off, none, nothing to do - the logs on
    // the card are listed all the same.
    std::function<bool()> debug;
    std::function<std::string()> log;
    std::function<void()> sync_log;
    // A picture of the screen, for /api/screenshot (shot::Shots::ask, the
    // server's thread: it must not wait). Unset: the box makes none.
    std::function<shot::Reply(const std::string& id)> screenshot;
};

struct Options {
    int max_clients = 16;                   // Safari opens several per video
    size_t file_chunk = 256u << 10;         // file bytes read ahead per client
    // Each client socket's kernel send buffer, bytes (0: the kernel's own,
    // which grows to megabytes): what a slow reader can hold of the box's RAM
    // beside file_chunk.
    int sndbuf = 0;
    // The sender's: bytes asked of the card ahead of what was sent, a
    // transfer (POSIX_FADV_WILLNEED; what was sent is let go of at once, so a
    // copy does not push the receiver's own pages out of the cache). 0: no
    // sender thread, every body read in chunks on the poll thread.
    size_t read_ahead = 2u << 20;
    // The sender's transfers' send buffers together (SO_SNDBUF, bytes; the
    // kernel doubles it), shared out among them, each at least sndbuf. 0:
    // each socket's as accepted.
    int send_budget = 0;
    const char* name = "httpd";             // the threads' and the log's
};

class Server {
    public:
        Server();
        ~Server();
        // Serve on `port` (every address). False if it cannot be bound.
        bool start(int port, Dvr dvr, Extension* ext = nullptr, Options opt = Options());
        void stop();
        bool running() const;
        // From any thread: the loop runs a turn now (an Extension's new data).
        void wake();
        int port() const;

        struct Impl;
    private:
        Impl* impl_ = nullptr;
};

} // namespace httpd

#endif
