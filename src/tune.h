// =============================================================================
// Last modified: 2026-11-29 11:43
// tune.h -- The search parameters of the tune build
//
// The search's parameters (search.h, and LMP_TABLE in search.cpp) are
// declared with FACON_TUNABLE where a constant takes constexpr. In a normal
// build the macro is constexpr: they are constants, and the compiled search
// is the same as with constexpr written out. In the tune build
// (-DFACON_TUNE=ON, CMakeLists.txt) it is inline: they are variables, each
// one a UCI option of its own -- "uci" lists them, "setoption" sets them --,
// and the "spsa" command prints them as the list an SPSA tuner starts from
// (uci.cpp). The tune build is for tuning only: its binary carries "-tune"
// in its name and version, and it is a little slower, every parameter
// being read from memory.
//
// Facon 1.9 -- Vaina
//   - Initial implementation: FACON_TUNABLE and TuneParam.
// =============================================================================

#pragma once

#ifdef FACON_TUNE
#  define FACON_TUNABLE inline
#else
#  define FACON_TUNABLE constexpr
#endif

#ifdef FACON_TUNE
// One parameter of the tune build, as its UCI option: an integer, whatever
// the type of the variable it sets. SearchWorker::tune_params() (search.cpp)
// holds them all, and SearchWorker::tune_apply() puts their values in
// place.
struct TuneParam {
    const char* name;     // the option's name: the parameter's own
    int*        target;   // the variable it sets, or nullptr when...
    double*     real;     // ...it sets this one, to value / 100
    int         def;      // the default: the parameter's compiled value
    int         value;    // the value set, the default until a setoption
    int         min;      // the range the option takes
    int         max;
    double      step;     // the SPSA perturbation at the end of a tune
};
#endif
