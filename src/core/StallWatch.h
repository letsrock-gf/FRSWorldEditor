#pragma once

// Says in the log what the editor's thread was doing whenever it stopped
// answering the window for a while: a second thread samples its call stack
// during the stall and writes the commonest ones when it ends.
namespace StallWatch {

// Called once by the thread that runs the message loop.
void Start();

// Called by the message loop at every turn: "still answering".
void Beat();

} // namespace StallWatch
