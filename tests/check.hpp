#pragma once

#include <iostream>
#include <string>

inline int failures = 0;

inline void check(bool ok, const char* what, const char* file, int line) {
    if (ok) return;
    ++failures;
    std::cerr << file << ":" << line << ": " << what << '\n';
}

inline void check_equal(const std::string& got, const std::string& expected, const char* file,
                        int line) {
    if (got == expected) return;
    ++failures;
    std::cerr << file << ":" << line << ": texts differ\n--- got\n"
              << got << "\n--- expected\n" << expected << "\n---\n";
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQUAL(got, expected) check_equal((got), (expected), __FILE__, __LINE__)
