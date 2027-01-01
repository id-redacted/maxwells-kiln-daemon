// Host shim so the real Arduino PID library (br3ttb/PID 1.2.1) builds in the native tests.
// millis() is the simulation clock, defined by the firing simulation (test/test_native_firing).
#ifndef WPROGRAM_SHIM_H
#define WPROGRAM_SHIM_H
unsigned long millis();
#endif
