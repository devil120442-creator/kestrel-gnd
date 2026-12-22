#pragma once
// An analog field whose rows are still coming (DecodedUnit::row_us), beside the
// finished field before it that still waits for its refresh. That one is done
// only just before the next field's first row, so the two always meet: the
// finished one stays the picture to show, and the newer one takes its place at
// the commit only if it may go up there and then (Renderer::early_safe). If it
// may not - the screen is being recorded, Refresh Sync does not hold it, a
// margin missed - the finished one goes up and the newer one follows whole, as
// with WHOLE FIELDS. Ptr: a pointer to a picture with early and row_us.
namespace display {

template <class Ptr>
class RaceNext {
public:
    // A picture taken from the queue, with waiting the one to show so far.
    // true: du is dealt with, waiting stays.
    bool offer(const Ptr& waiting, const Ptr& du) {
        if (!du->early) { next_ = nullptr; return false; }   // a newer whole one
        if (!waiting || waiting->early) return false;
        if (du->row_us > 0) next_ = du;   // (any other early one: its whole one follows)
        return true;
    }
    // The commit for the next refresh, waiting about to go up at it: the newer
    // field instead if safe(it). true: waiting is now that one.
    template <class Safe>
    bool commit(Ptr& waiting, Safe safe) {
        if (!next_) return false;
        const Ptr n = next_;
        next_ = nullptr;
        if (!waiting || waiting->early || !safe(n)) return false;
        waiting = n;
        return true;
    }
    void reset() { next_ = nullptr; }

private:
    Ptr next_{};
};

}  // namespace display
