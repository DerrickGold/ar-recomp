// The imported uPD77C25 core and the DSP-1 device in one translation unit, like
// dsp_accuracy_unit.cpp: the per-access stepping loop inlines the core without LTO.
#include "accuracy/upd77c25.cpp"
#include "dsp1.cpp"
