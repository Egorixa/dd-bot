#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "store.hpp"

// Daily copies of the database next to it, and a weekly one sent to the owner.
class Backup {
public:
    Backup(Store& store, std::filesystem::path directory, std::int64_t owner);

    // Makes a copy if it is time. Returns the reason if that has failed, otherwise "".
    std::string tick(std::int64_t now);

private:
    void make_copy(const std::filesystem::path& file);
    void remove_old_copies();

    Store& store_;
    std::filesystem::path directory_;
    std::int64_t owner_;
    std::int64_t next_attempt_ = 0;
    std::int64_t reported_day_ = 0;
};
