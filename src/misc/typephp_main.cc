#ifdef PPROF_ON
#include <gperftools/profiler.h>
#endif

#include <typephp_runtime.h>

#ifndef TYPEPHP_PROJECT_NAME
#error "TYPEPHP_PROJECT_NAME must be defined for the embedded runtime"
#endif

TYPEPHP_EMBED_GET_MODULE_FUNCTION(TYPEPHP_PROJECT_NAME);
TYPEPHP_EMBED_PRE_SHUTDOWN_FUNCTION(TYPEPHP_PROJECT_NAME);
#ifdef TYPEPHP_PROJECT_SEPARATE_ENTRY
TYPEPHP_EMBED_RUN_MAIN_FUNCTION(TYPEPHP_PROJECT_NAME);
#endif

TYPEPHP_RUNTIME_INIT_FUNCTION(TYPEPHP_PROJECT_NAME) {
#ifdef TYPEPHP_PROJECT_SEPARATE_ENTRY
    return typephp_runtime_start_with_entry(TYPEPHP_EMBED_GET_MODULE(TYPEPHP_PROJECT_NAME),
                                            TYPEPHP_EMBED_PRE_SHUTDOWN(TYPEPHP_PROJECT_NAME),
                                            TYPEPHP_EMBED_RUN_MAIN(TYPEPHP_PROJECT_NAME),
                                            argc,
                                            argv);
#else
    // Existing compiler binaries still generate application entry in RINIT.
    return typephp_runtime_start(
        TYPEPHP_EMBED_GET_MODULE(TYPEPHP_PROJECT_NAME), TYPEPHP_EMBED_PRE_SHUTDOWN(TYPEPHP_PROJECT_NAME), argc, argv);
#endif
}

TYPEPHP_RUNTIME_SHUTDOWN_FUNCTION(TYPEPHP_PROJECT_NAME) {
    typephp_runtime_stop();
}

#ifndef TYPEPHP_NO_MAIN
int main(int cpp_argc, char **cpp_argv) {
    int rc = 0;
#ifdef PPROF_ON
    ProfilerStart(PROF_OUTPUT_FILE);
#endif
    rc = TYPEPHP_RUNTIME_INIT(TYPEPHP_PROJECT_NAME)(cpp_argc, cpp_argv);
#ifdef PPROF_ON
    ProfilerStop();
#endif
    TYPEPHP_RUNTIME_SHUTDOWN(TYPEPHP_PROJECT_NAME)();
    return rc;
}
#endif
