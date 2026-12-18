#pragma once
// A memo of Cubase's text-width measuring for text outside ASCII (textmemo.cpp).
namespace cucu::textmemo {

// lateStart: hooks DrawDevice::measureText (enabled with the other core hooks). False when it cannot (an unmapped build,
// a hook that did not take): the widths are then measured every time, as Cubase does.
bool start();
// runtimeStop: the hook answers by calling Cubase from here on; the table is emptied and the totals are logged.
void stop();

} // namespace cucu::textmemo
