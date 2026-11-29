/* SPDX-License-Identifier: GPL-3.0-or-later */
/* (longshot) The environment variables only the real environment may set (host/hos_main.c env_sandbox_own).
   Written from builder/crates/build-core/src/env_own.rs (build_core::env_own::c_header): change the list there, then
   copy c_header()'s text here; its test fails while the two differ. */
#pragma once

#define HOS_ENV_OWN_PREFIX "LONGSHOT_SANDBOX_"
static const char *const hos_env_own[] = {
    "HOS_SANDBOX",
    "LONGSHOT_BUILDER_PIPES",
    "LONGSHOT_PADS_FD",
    "LONGSHOT_CRASH_BY_BUILDER",
    "LONGSHOT_CRASH_DUMP",
    "LONGSHOT_SANDBOX_NOTE",
    "LONGSHOT_SANDBOX_USER",
    "LONGSHOT_NUP_HANDLE",
    "LONGSHOT_SANDBOX_NEEDS",
    "LONGSHOT_SANDBOX_BY_BUILDER",
    "LONGSHOT_SANDBOX_PRIVATE",
    "LONGSHOT_LOG_PATH",
    "LONGSHOT_CONTROL_BY_BUILDER",
    0,
};
