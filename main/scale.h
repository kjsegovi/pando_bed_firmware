#pragma once
#include "reading.h"
// Copies the current cell states. Blocks while a capture (test/tare/cal) runs.
void scale_snapshot(cell_t cells[4]);
