/* hs_save_over.h -- the first start of a new title folder brings this edition's save along from an older folder.
 *
 * Until v0.1.x every edition was the title PPSA99202; since 0.2.0 each has its disc id as its folder. A player who renames the old folder
 * keeps the saves in it; one who copies the new folder beside the old one would start without. So, once in a folder's life:
 *   - only at its first start (launch 1 and no hs-save-over.txt, which is written then whatever was found): a save deleted later stays deleted
 *     (a copy cut by a power loss is the one thing a later start takes up again);
 *   - only when it has no save folder of its own for this edition (the disc id in its name);
 *   - looks for <title folder>/gamedata/dev_hdd0/home/00000001/savedata/<disc id>-GAMEAUTOSAVE in the old title folder and the four new ones,
 *     in the places ShadowMount+ takes titles from, and takes the newest (USERDATA.DAT's time);
 *   - copies it under another name, compares sizes, and renames it at the end; on any fault that copy is taken away and the game starts as before.
 * Other folders are only read. HS_SAVE_OVER=0 in hs-env.txt: off. Plain C library and POSIX, so the PC test runs the same code
 * (scripts/ps5/save_over_test.cpp). */
#ifndef HS_SAVE_OVER_H
#define HS_SAVE_OVER_H
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace hs_save_over {

inline int make_dir(const std::string& p)
{
#ifdef _WIN32
    return mkdir(p.c_str());
#else
    return mkdir(p.c_str(), 0777);
#endif
}

inline bool is_dir(const std::string& p) { struct stat s; return stat(p.c_str(), &s) == 0 && (s.st_mode & S_IFMT) == S_IFDIR; }
inline long long file_size(const std::string& p, time_t* when = nullptr)
{
    struct stat s;
    if (stat(p.c_str(), &s) != 0 || (s.st_mode & S_IFMT) != S_IFREG) return -1;
    if (when) *when = s.st_mtime;
    return (long long)s.st_size;
}

/* the disc's own id, out of its PARAM.SFO: "" when it cannot be read */
inline std::string disc_id(const std::string& sfo)
{
    std::vector<unsigned char> b;
    if (FILE* f = std::fopen(sfo.c_str(), "rb")) {
        unsigned char t[4096]; size_t k;
        while (b.size() < 65536 && (k = std::fread(t, 1, sizeof t, f)) > 0) b.insert(b.end(), t, t + k);
        std::fclose(f);
    }
    auto u32 = [&](size_t o) { return o + 4 <= b.size() ? (size_t)b[o] | (size_t)b[o + 1] << 8 | (size_t)b[o + 2] << 16 | (size_t)b[o + 3] << 24 : (size_t)-1; };
    if (b.size() < 20 || std::memcmp(b.data(), "\0PSF", 4) != 0) return "";
    const size_t keys = u32(8), vals = u32(12), n = u32(16);
    for (size_t i = 0; i < n && i < 256; i++) {
        const size_t e = 20 + 16 * i;
        if (e + 16 > b.size()) break;
        const size_t k = keys + (b[e] | (size_t)b[e + 1] << 8), v = vals + u32(e + 12);
        if (k + 9 > b.size() || std::memcmp(b.data() + k, "TITLE_ID", 9) != 0) continue;
        if (v + 9 > b.size()) return "";
        const std::string id((const char*)b.data() + v, 9);
        for (int c = 0; c < 9; c++) if (c < 4 ? id[c] < 'A' || id[c] > 'Z' : id[c] < '0' || id[c] > '9') return "";
        return id;
    }
    return "";
}

constexpr const char* kFiles[] = { "USERDATA.DAT", "PARAM.PFD", "PARAM.SFO" };       /* a save folder of this game; PARAM.PFD may be missing */
constexpr const char* kSaves = "/gamedata/dev_hdd0/home/00000001/savedata";

inline bool copy_file(const std::string& from, const std::string& to)
{
    const long long want = file_size(from);
    if (want <= 0 || want > (8 << 20)) return false;
    FILE* in = std::fopen(from.c_str(), "rb");
    FILE* out = in ? std::fopen(to.c_str(), "wb") : nullptr;
    bool ok = in && out;
    long long done = 0;
    char t[16384]; size_t k;
    while (ok && (k = std::fread(t, 1, sizeof t, in)) > 0) { ok = std::fwrite(t, 1, k, out) == k; done += (long long)k; }
    if (in) { ok = ok && !std::ferror(in); std::fclose(in); }
    if (out) ok = std::fclose(out) == 0 && ok;
    return ok && done == want && file_size(to) == want;
}

/* the folders ShadowMount+ takes titles from, as a running game sees them */
inline std::vector<std::string> places()
{
    std::vector<std::string> v = { "/data/homebrew", "/data/etaHEN/games" };
    auto drive = [&](const std::string& r) { if (is_dir(r)) for (const char* s : { "/homebrew", "", "/etaHEN/games" }) v.push_back(r + s); };
    for (int i = 0; i < 8; i++) drive("/mnt/usb" + std::to_string(i));
    for (int i = 0; i < 2; i++) drive("/mnt/ext" + std::to_string(i));
    return v;
}

/* the unfinished copy taken away: only what this file itself wrote */
inline void drop(const std::string& part)
{
    if (!is_dir(part)) return;
    for (const char* f : kFiles) std::remove((part + "/" + f).c_str());
    rmdir(part.c_str());
}

/* own = this title's folder ("/app0"), launch = its start number (1 = the first). Returns 1 copied, 0 nothing to do, -1 a fault; one log line. */
template <class Say>
int run(const std::string& own, const std::string& sfo, int launch, const std::vector<std::string>& where, Say say)
{
    const char* sw = std::getenv("HS_SAVE_OVER");
    if (sw && *sw == '0') { say("[save-over] off (HS_SAVE_OVER=0)"); return 0; }
    const std::string mark = own + "/hs-save-over.txt";
    const std::string id = disc_id(sfo);
    const std::string name = id + "-GAMEAUTOSAVE", saves = own + kSaves, mine = saves + "/" + name, part = saves + "/HS-COPY-" + id;
    const bool cut = !id.empty() && is_dir(part);
    if (!cut && (launch != 1 || file_size(mark) >= 0)) return 0;                  /* not this folder's first start: nothing, no line */
    if (FILE* m = std::fopen(mark.c_str(), "w")) {
        std::fputs("This folder has been started: saves of an older folder are looked for at the first start only.\n", m);
        std::fclose(m);
    }
    if (id.empty()) { say("[save-over] first start: the disc's id cannot be read, nothing looked for"); return 0; }
    if (is_dir(mine)) { drop(part); say(("[save-over] first start: this folder has its own " + id + " save already").c_str()); return 0; }
    std::string best;
    time_t newest = 0;
    int seen = 0;
    for (const std::string& w : where)
        for (const char* t : { "PPSA99202", "BCUS98132", "BCES00078", "BCAS20016", "BCJS30016" }) {
            const std::string d = w + "/" + t + kSaves + "/" + name;
            time_t when = 0;
            if (file_size(d + "/USERDATA.DAT", &when) <= 0 || file_size(d + "/PARAM.SFO") <= 0) continue;
            seen++;
            if (best.empty() || when > newest) { best = d; newest = when; }
        }
    if (best.empty()) { drop(part); say(("[save-over] first start: no older " + id + " save found").c_str()); return 0; }
    std::string p = own;
    for (const char* s : { "/gamedata", "/dev_hdd0", "/home", "/00000001", "/savedata" }) make_dir(p += s);
    bool ok = is_dir(saves) && (is_dir(part) || make_dir(part) == 0);
    for (const char* f : kFiles)
        if (ok && !(f == kFiles[1] && file_size(best + "/" + f) < 0)) ok = copy_file(best + "/" + f, part + "/" + f);
    ok = ok && std::rename(part.c_str(), mine.c_str()) == 0 && file_size(mine + "/USERDATA.DAT") > 0;
    if (!ok) {
        drop(part);
        say(("[save-over] first start: could not copy the save from " + best + ", starting without it").c_str());
        return -1;
    }
    say(("[save-over] first start: save copied from " + best + " (" + std::to_string(seen) + " found, the newest taken; the old one is untouched)").c_str());
    return 1;
}

} // namespace hs_save_over
#endif
