// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: Apache-2.0

// Include this in one source file of a C or C++ test program.
//
// A test program starts in the neutral "C" locale. Desktop programs do not: GTK
// calls setlocale() at start-up, and from then on strtod("1.5") returns 1 in
// every country that writes a decimal comma. This header makes the test program
// do the same, but only while rselsewhere runs it.
//
// Define RSELSEWHERE_STREAMS first to change the default C++ stream locale too.
#ifndef RSELSEWHERE_HPP
#define RSELSEWHERE_HPP

#include <clocale>
#include <cstdio>
#include <cstdlib>
#ifdef RSELSEWHERE_STREAMS
#include <locale>
#endif

namespace rselsewhere {

struct UseSystemLocale {
    UseSystemLocale() {
        const char* seen = std::getenv("RSELSEWHERE");
        if (!seen) return;
        // Tells rselsewhere that this program does follow the system locale.
        if (std::FILE* f = std::fopen(seen, "a")) std::fclose(f);
#ifdef RSELSEWHERE_STREAMS
        std::locale::global(std::locale(""));
#endif
        std::setlocale(LC_ALL, "");
    }
};

inline const UseSystemLocale use_system_locale;

}  // namespace rselsewhere

#endif
