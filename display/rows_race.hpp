#pragma once
// A picture whose rows are written into its buffer as they come, at a steady
// pace - an analog field (DecodedUnit::row_us) - put up before its last row is
// in: each refresh still shows one whole picture as long as every row is in
// its buffer before the scan-out reaches it. The scan-out and the rows both
// run top to bottom at a steady pace, so where both ends of the picture are in
// time, every row between them is.
namespace display {

// May such a picture go up at the vblank at vblank_us? Its last row is in at
// last_in_us, the rows come row_us apart (its first one rows - 1 of them
// earlier), the scan-out reaches its first and last rows top_us and bottom_us
// after the vblank, and each row must be in margin_us before that. 0 = no.
inline bool rows_race_ok(double vblank_us, double top_us, double bottom_us, double last_in_us, double row_us,
                         int rows, double margin_us) {
    if (rows <= 0 || row_us <= 0 || last_in_us <= 0) return false;
    const double first_in_us = last_in_us - (rows - 1) * row_us;
    return vblank_us + top_us >= first_in_us + margin_us && vblank_us + bottom_us >= last_in_us + margin_us;
}

// May such a picture race at all on this screen? Only where the scan-out takes
// at least as long from its first row to its last as the rows take to come (a
// screen at the camera's rate): there the top decides and the window is the
// margin. Where the scan-out is faster (a 60 Hz mode stretched to a 50 Hz
// camera by FOLLOW) the last row decides and the window is a fraction of a
// millisecond, under the lock's own wander: such a field goes up whole, as
// without LOW DELAY.
inline bool rows_race_fits(double top_us, double bottom_us, double row_us, int rows) {
    return rows > 1 && row_us > 0 && bottom_us - top_us >= (rows - 1) * row_us;
}

// The time such a picture is ready for the display lock (DisplayLock::note_unit):
// the vblank that puts it up must be no sooner than commit_margin_us after
// it. Now (its first row is in), or later where the scan-out would otherwise
// overtake its last row - a screen that scans the picture faster than its rows
// come.
inline double rows_ready_us(double now_us, double last_in_us, double bottom_us, double margin_us,
                            double commit_margin_us) {
    const double r = last_in_us + margin_us - bottom_us - commit_margin_us;
    return r > now_us ? r : now_us;
}

}  // namespace display
