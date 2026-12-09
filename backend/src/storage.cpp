#include "../include/storage.hpp"
#include <fstream>
#include <iostream>

template <typename T>
bool write_data(std::ostream& out, const T& data) {
    out.write((const char*)&data, sizeof(T));
    return out.good();
}

template <typename T>
bool read_data(std::istream& in, T& data) {
    in.read((char*)&data, sizeof(T));
    return in.gcount() == sizeof(T);
}

BinaryStorage::BinaryStorage(const std::string& data_dir) : dir_(data_dir) {}

bool BinaryStorage::ensure_file_with_header(const std::string& path) {
    std::ifstream check(path, std::ios::binary);
    if (check.good()) {
        FileHeader hdr{};
        if (read_data(check, hdr) && std::strncmp(hdr.magic, "HFZH", 4) == 0) {
            return true;
        }
        std::cerr << "Invalid header in: " << path << "\n";
        return false;
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    FileHeader hdr{{'H', 'F', 'Z', 'H'}, 1, 0};
    write_data(out, hdr);
    out.flush();
    return out.good();
}

bool BinaryStorage::init_all(SystemConfig& cfg,
                             std::vector<AyahRecord>& ayahs,
                             std::vector<UserDiskRecord>& users) {
    if (!load_or_create_config(cfg)) return false;
    if (!load_ayahs(ayahs)) return false;
    if (!ensure_file_with_header(dir_ + "/users.bin")) return false;
    if (!ensure_file_with_header(dir_ + "/history.log")) return false;
    if (!ensure_file_with_header(dir_ + "/history.idx")) return false;
    if (!ensure_file_with_header(dir_ + "/snapshots.bin")) return false;
    if (!ensure_file_with_header(dir_ + "/snapshots.idx")) return false;
    return load_users(users);
}

bool BinaryStorage::load_or_create_config(SystemConfig& cfg) {
    std::string path = dir_ + "/config.bin";
    std::ifstream in(path, std::ios::binary);
    if (in.good()) {
        FileHeader hdr{};
        if (!read_data(in, hdr) || std::strncmp(hdr.magic, "HFZH", 4) != 0) return false;
        return read_data(in, cfg);
    }

    cfg = SystemConfig{15, 3600, 10, 5, 50, {1, 3, 7, 14, 30}, 1, 0, {0, 0}};
    return save_config(cfg);
}

bool BinaryStorage::save_config(const SystemConfig& cfg) {
    std::ofstream out(dir_ + "/config.bin", std::ios::binary | std::ios::trunc);
    if (!out) return false;
    FileHeader hdr{{'H', 'F', 'Z', 'H'}, 1, 1};
    write_data(out, hdr);
    write_data(out, cfg);
    out.flush();
    return out.good();
}

bool BinaryStorage::load_ayahs(std::vector<AyahRecord>& ayahs) {
    std::ifstream in(dir_ + "/ayahs.bin", std::ios::binary);
    if (!in) return false;

    FileHeader hdr{};
    if (!read_data(in, hdr) || std::strncmp(hdr.magic, "HFZH", 4) != 0) return false;

    ayahs.resize(hdr.record_count);
    for (uint64_t i = 0; i < hdr.record_count; ++i) {
        if (!read_data(in, ayahs[i])) return false;
    }
    return true;
}

bool BinaryStorage::load_users(std::vector<UserDiskRecord>& users) {
    std::ifstream in(dir_ + "/users.bin", std::ios::binary);
    if (!in) return false;

    FileHeader hdr{};
    if (!read_data(in, hdr)) return false;

    users.resize(hdr.record_count);
    for (uint64_t i = 0; i < hdr.record_count; ++i) {
        if (!read_data(in, users[i])) return false;
    }
    return true;
}

bool BinaryStorage::append_user(const UserDiskRecord& user) {
    std::fstream fs(dir_ + "/users.bin", std::ios::binary | std::ios::in | std::ios::out);
    if (!fs) return false;

    FileHeader hdr{};
    read_data(fs, hdr);

    long long offset = sizeof(FileHeader) + hdr.record_count * sizeof(UserDiskRecord);
    fs.seekp(offset);
    write_data(fs, user);

    hdr.record_count += 1;
    fs.seekp(0);
    write_data(fs, hdr);
    fs.flush();
    return fs.good();
}

bool BinaryStorage::update_user_progress(uint32_t student_id, uint16_t ayah_id,
                                         const UserHeader& header, const AyahProgress& prog) {
    std::fstream fs(dir_ + "/users.bin", std::ios::binary | std::ios::in | std::ios::out);
    if (!fs) return false;

    long long user_start = sizeof(FileHeader) + student_id * sizeof(UserDiskRecord);
    fs.seekp(user_start);
    write_data(fs, header);

    long long prog_start = user_start + sizeof(UserHeader) + ayah_id * sizeof(AyahProgress);
    fs.seekp(prog_start);
    write_data(fs, prog);
    fs.flush();
    return fs.good();
}

bool BinaryStorage::append_history(const HistoryRecord& rec) {
    std::fstream fs(dir_ + "/history.log", std::ios::binary | std::ios::in | std::ios::out);
    if (!fs) return false;

    FileHeader hdr{};
    read_data(fs, hdr);

    long long offset = sizeof(FileHeader) + hdr.record_count * sizeof(HistoryRecord);
    fs.seekp(offset);
    write_data(fs, rec);

    hdr.record_count += 1;
    fs.seekp(0);
    write_data(fs, hdr);
    fs.flush();
    return fs.good();
}