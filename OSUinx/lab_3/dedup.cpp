#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

using namespace std;
namespace fs = filesystem;

class Sha256 {
public:
    Sha256() { reset(); }

    void reset() {
        static const uint32_t init[8] = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        memcpy(h_, init, sizeof(h_));
        buflen_ = 0;
        total_ = 0;
    }

    void update(const uint8_t* data, size_t len) {
        total_ += len;
        while (len > 0) {
            size_t take = min(len, sizeof(buf_) - buflen_);
            memcpy(buf_ + buflen_, data, take);
            buflen_ += take;
            data += take;
            len -= take;
            if (buflen_ == sizeof(buf_)) {
                transform(buf_);
                buflen_ = 0;
            }
        }
    }

    string finish() {
        const uint64_t bits = total_ * 8;
        const uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (buflen_ != 56) update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
        update(len, 8);

        static const char hex[] = "0123456789abcdef";
        string out;
        for (uint32_t word : h_)
            for (int shift = 28; shift >= 0; shift -= 4) out += hex[(word >> shift) & 0xf];
        return out;
    }

private:
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void transform(const uint8_t* block) {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(block[4 * i]) << 24) | (uint32_t(block[4 * i + 1]) << 16) |
                   (uint32_t(block[4 * i + 2]) << 8) | uint32_t(block[4 * i + 3]);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = h + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
        h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }

    uint32_t h_[8];
    uint8_t buf_[64];
    size_t buflen_;
    uint64_t total_;
};


static const size_t CHUNK = 64 * 1024;
static bool hash_file(const fs::path& path, string& out) {
    ifstream in(path, ios::binary);
    if (!in) return false;
    Sha256 sha;
    vector<char> buf(CHUNK);
    while (in.read(buf.data(), buf.size()) || in.gcount() > 0)
        sha.update(reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(in.gcount()));
    if (in.bad()) return false;
    out = sha.finish();
    return true;
}

static bool same_content(const fs::path& a, const fs::path& b) {
    ifstream fa(a, ios::binary), fb(b, ios::binary);
    if (!fa || !fb) return false;
    vector<char> ba(CHUNK), bb(CHUNK);
    for (;;) {
        fa.read(ba.data(), ba.size());
        fb.read(bb.data(), bb.size());
        streamsize na = fa.gcount(), nb = fb.gcount();
        if (na != nb || memcmp(ba.data(), bb.data(), static_cast<size_t>(na)) != 0) return false;
        if (na == 0) return !fa.bad() && !fb.bad();
    }
}

struct Entry {
    fs::path path;
    dev_t dev;
    ino_t ino;
    nlink_t nlink;
    uintmax_t size;
    string hash;
};

static int replace_with_link(const fs::path& keeper, const fs::path& target) {
    static unsigned counter = 0;
    fs::path tmp = target.parent_path() /
                   (".dedup-" + to_string(getpid()) + "-" + to_string(counter++) + ".tmp");
    if (::link(keeper.c_str(), tmp.c_str()) != 0) return errno;
    if (::rename(tmp.c_str(), target.c_str()) != 0) {
        int err = errno;
        ::unlink(tmp.c_str());
        return err;
    }
    return 0;
}

static void usage(FILE* out, const char* prog) {
    fprintf(out,
            "Использование: %s [-n] [-v] [-m] каталог\n"
            "  -n  только показать, что будет сделано (ничего не менять)\n"
            "  -v  подробный вывод\n"
            "  -m  объединять только файлы с одинаковыми правами и владельцем\n"
            "Коды возврата: 0 успех, 1 неверные аргументы, 2 каталог недоступен,\n"
            "               3 были ошибки при обработке отдельных файлов\n",
            prog);
}

int main(int argc, char** argv) {
    bool dry = false, verbose = false, same_meta = false, opts_done = false;
    const char* dir = nullptr;

    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (!opts_done && a == "--") opts_done = true;
        else if (!opts_done && a == "-n") dry = true;
        else if (!opts_done && a == "-v") verbose = true;
        else if (!opts_done && a == "-m") same_meta = true;
        else if (!opts_done && (a == "-h" || a == "--help")) { usage(stdout, argv[0]); return 0; }
        else if (!opts_done && a.size() > 1 && a[0] == '-') { usage(stderr, argv[0]); return 1; }
        else if (!dir) dir = argv[i];
        else { usage(stderr, argv[0]); return 1; }
    }
    if (!dir) { usage(stderr, argv[0]); return 1; }

    error_code ec;
    if (!fs::is_directory(dir, ec)) {
        fprintf(stderr, "dedup: '%s' не является каталогом\n", dir);
        return 2;
    }

    map<string, vector<Entry>> groups;
    map<pair<dev_t, ino_t>, nlink_t> links_left;  // для подсчёта освобождённого места
    size_t scanned = 0, errors = 0;

    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    if (ec) {
        fprintf(stderr, "dedup: не удалось открыть '%s': %s\n", dir, ec.message().c_str());
        return 2;
    }
    while (it != end) {
        const fs::path p = it->path();
        struct stat st;
        if (::lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            ++scanned;
            Entry e{p, st.st_dev, st.st_ino, st.st_nlink, static_cast<uintmax_t>(st.st_size), {}};
            if (!hash_file(p, e.hash)) {
                fprintf(stderr, "dedup: не удалось прочитать '%s': %s\n", p.c_str(), strerror(errno));
                ++errors;
            } else {
                string key = to_string(static_cast<unsigned long long>(st.st_dev)) + ":" + e.hash;
                if (same_meta)
                    key += ":" + to_string(st.st_mode) + ":" + to_string(st.st_uid) + ":" +
                           to_string(st.st_gid);
                links_left[{st.st_dev, st.st_ino}] = st.st_nlink;
                if (verbose) printf("%s  %s\n", e.hash.c_str(), p.c_str());
                groups[key].push_back(std::move(e));
            }
        }
        it.increment(ec);
        if (ec) {
            fprintf(stderr, "dedup: ошибка обхода каталога: %s\n", ec.message().c_str());
            ++errors;
            break;
        }
    }
    size_t dup_groups = 0, replaced = 0;
    uintmax_t freed = 0;

    for (auto& kv : groups) {
        vector<Entry>& v = kv.second;
        if (v.size() < 2) continue;
        sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
        ++dup_groups;

        const Entry* keeper = &v[0];
        for (size_t i = 1; i < v.size(); ++i) {
            const Entry& e = v[i];
            if (e.ino == keeper->ino) continue;

            if (!same_content(keeper->path, e.path)) {
                fprintf(stderr, "dedup: '%s' и '%s' различаются (коллизия хэша или файл изменили), пропуск\n",
                        keeper->path.c_str(), e.path.c_str());
                ++errors;
                continue;
            }
            if (!dry) {
                int err = replace_with_link(keeper->path, e.path);
                if (err == EMLINK) {
                    fprintf(stderr, "dedup: достигнут предел числа ссылок на '%s', берём '%s' как основной\n",
                            keeper->path.c_str(), e.path.c_str());
                    keeper = &e;
                    continue;
                }
                if (err != 0) {
                    fprintf(stderr, "dedup: не удалось заменить '%s': %s\n", e.path.c_str(), strerror(err));
                    ++errors;
                    continue;
                }
            }
            ++replaced;
            nlink_t& left = links_left[{e.dev, e.ino}];
            if (left > 0 && --left == 0) freed += e.size;
            printf("%s %s -> %s\n", dry ? "[пробный запуск]" : "ссылка:", e.path.c_str(), keeper->path.c_str());
        }
    }

    printf("\nФайлов просмотрено: %zu\nГрупп дубликатов:  %zu\nЗаменено ссылками: %zu%s\n"
           "Освобождено:        %ju байт\nОшибок:            %zu\n",
           scanned, dup_groups, replaced, dry ? " (пробный запуск, файлы не изменены)" : "",
           static_cast<uintmax_t>(freed), errors);
    return errors ? 3 : 0;
}
