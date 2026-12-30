/* ps5title/hs_save_over.h against stand-in folders on the PC:  save_over_test <an empty folder>   (exit 0 = all right) */
#include "../../ps5title/hs_save_over.h"
using std::string;
static int bad = 0, no = 0;
static string root, said;
static void check(bool c, const char* what) { std::printf("%s %s\n", c ? "ok  " : "BAD ", what); if (!c) bad++; }
static void dirs(const string& p) { for (size_t i = root.size() + 1; i <= p.size(); i++) if (i == p.size() || p[i] == '/') hs_save_over::make_dir(p.substr(0, i)); }
static void put(const string& p, const string& b) { dirs(p.substr(0, p.rfind('/'))); if (FILE* f = std::fopen(p.c_str(), "wb")) { std::fwrite(b.data(), 1, b.size(), f); std::fclose(f); } }
static string get(const string& p) { string b; if (FILE* f = std::fopen(p.c_str(), "rb")) { char t[512]; size_t k; while ((k = std::fread(t, 1, 512, f)) > 0) b.append(t, k); std::fclose(f); } return b; }
#ifdef _WIN32
#include <sys/utime.h>
#define utimbuf _utimbuf
#define utime _utime
#else
#include <utime.h>
#endif
static string sfo(const string& id)
{
    string b("\0PSF\1\1\0\0", 8); auto u = [&](unsigned v, int n) { while (n--) { b += (char)v; v >>= 8; } };
    u(36, 4); u(48, 4); u(1, 4); u(0, 2); u(0x204, 2); u(10, 4); u(16, 4); u(0, 4); b += string("TITLE_ID\0\0\0\0", 12) + id; b.append(16 - id.size(), 0); return b;
}
struct Case { string own, drive, sfo; std::vector<string> where; };
static Case fresh(const string& id = "BCUS98132")
{
    Case c; const string d = root + "/c" + std::to_string(++no); c.own = d + "/app0"; c.drive = d + "/usb/homebrew"; c.sfo = c.own + "/PARAM.SFO";
    dirs(c.own); dirs(c.drive); put(c.sfo, sfo(id)); c.where = { d + "/nothing-here", c.drive }; said.clear(); return c;
}
static string sv(const string& f, const string& id = "BCUS98132") { return f + hs_save_over::kSaves + "/" + id + "-GAMEAUTOSAVE"; }
static void save(const string& f, const string& text, time_t when, const string& id = "BCUS98132")
{
    put(sv(f, id) + "/USERDATA.DAT", text); put(sv(f, id) + "/PARAM.SFO", "sfo " + text); put(sv(f, id) + "/PARAM.PFD", "pfd");
    const string u = sv(f, id) + "/USERDATA.DAT"; utimbuf t{ when, when }; time_t is = 0;
    if (utime(u.c_str(), &t) != 0 || hs_save_over::file_size(u, &is) < 0 || is != when) { std::printf("BAD  the test could not set a file time (%lld)\n", (long long)when); bad++; }
}
static int go(const Case& c, int launch = 1) { return hs_save_over::run(c.own, c.sfo, launch, c.where, [](const char* m) { said += m; said += '\n'; }); }
static bool nothing(const Case& c) { return !hs_save_over::is_dir(sv(c.own)) && !hs_save_over::is_dir(c.own + hs_save_over::kSaves + "/HS-COPY-BCUS98132"); }
int main(int n, char** a)
{
    if (n < 2) return 2;
    root = a[1];
    { Case c = fresh(); check(go(c) == 0 && nothing(c) && said.find("no older") != string::npos && !hs_save_over::is_dir(c.own + "/gamedata"), "no save anywhere: a line, nothing made"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); check(go(c) == 1 && get(sv(c.own) + "/USERDATA.DAT") == "old" && get(sv(c.own) + "/PARAM.SFO") == "sfo old" && get(sv(c.own) + "/PARAM.PFD") == "pfd", "one old folder: copied whole");
      check(get(sv(c.drive + "/PPSA99202") + "/USERDATA.DAT") == "old", "the old save is still there");
      check(said.find('\n') == said.size() - 1, "one log line");
      for (const char* f : hs_save_over::kFiles) std::remove((sv(c.own) + "/" + f).c_str());
      rmdir(sv(c.own).c_str()); said.clear(); check(go(c, 2) == 0 && go(c, 1) == 0 && nothing(c) && said.empty(), "a save deleted on purpose stays deleted, by the start number and by the marker"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "older", 1700000000 + 1000); save(c.drive + "/BCJS30016", "newer", 1700000000 + 2000); check(go(c) == 1 && get(sv(c.own) + "/USERDATA.DAT") == "newer", "two candidates: the newest"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "newer", 1700000000 + 2000); save(c.drive + "/BCJS30016", "older", 1700000000 + 1000); check(go(c) == 1 && get(sv(c.own) + "/USERDATA.DAT") == "newer", "the same the other way round"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "europe", 1700000000 + 1000, "BCES00078"); check(go(c) == 0 && nothing(c), "another edition's save only: left alone"); }
    { Case c = fresh("BCES00078"); save(c.drive + "/PPSA99202", "europe", 1700000000 + 1000, "BCES00078"); save(c.drive + "/PPSA99202", "us", 1700000000 + 2000); check(go(c) == 1 && get(sv(c.own, "BCES00078") + "/USERDATA.DAT") == "europe" && nothing(c), "the Europe disc takes the Europe save"); }
    { Case c = fresh(); save(c.own, "mine", 1700000000 + 1000); save(c.drive + "/PPSA99202", "old", 1700000000 + 2000); check(go(c) == 0 && get(sv(c.own) + "/USERDATA.DAT") == "mine", "an own save already there: never overwritten"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); put(sv(c.drive + "/PPSA99202") + "/PARAM.PFD", ""); check(go(c) == -1 && nothing(c) && said.find("could not copy") != string::npos, "a copy that fails halfway: nothing left behind"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "whole", 1700000000 + 1000); put(c.own + hs_save_over::kSaves + string("/HS-COPY-BCUS98132/USERDATA.DAT"), "cut"); put(c.own + "/hs-save-over.txt", "x"); check(go(c, 2) == 1 && get(sv(c.own) + "/USERDATA.DAT") == "whole", "a copy cut by a power loss: written anew at the next start");
      said.clear(); check(go(c, 3) == 0 && said.empty(), "and then never again"); }
    { Case c = fresh(); save(c.own, "mine", 1700000000 + 1000); put(c.own + hs_save_over::kSaves + string("/HS-COPY-BCUS98132/USERDATA.DAT"), "cut"); save(c.drive + "/PPSA99202", "old", 1700000000 + 2000);
      check(go(c, 2) == 0 && get(sv(c.own) + "/USERDATA.DAT") == "mine" && !hs_save_over::is_dir(c.own + hs_save_over::kSaves + "/HS-COPY-BCUS98132"), "a cut copy beside a save made since: the save stays, the copy goes"); }
    { Case c = fresh(); put(c.own + "/gamedata", "a file in the way"); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); check(go(c) == -1 && nothing(c) && get(c.own + "/gamedata") == "a file in the way", "the own folder cannot be written: starts without"); }
    { Case c = fresh(); c.where = { root + "/no-drive" }; check(go(c) == 0 && nothing(c), "a drive that cannot be read: starts without"); }
    { Case c = fresh(); put(c.sfo, "junk"); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); check(go(c) == 0 && nothing(c), "no disc id: nothing looked for"); }
    { Case c = fresh(); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); check(go(c, 7) == 0 && nothing(c) && said.empty(), "a folder that has been played (a renamed one): untouched"); }
#ifdef _WIN32
    _putenv("HS_SAVE_OVER=0");
#else
    setenv("HS_SAVE_OVER", "0", 1);
#endif
    { Case c = fresh(); save(c.drive + "/PPSA99202", "old", 1700000000 + 1000); check(go(c) == 0 && nothing(c), "HS_SAVE_OVER=0: off"); }
    if (n > 2) check(hs_save_over::disc_id(a[2]).size() == 9, "a real PARAM.SFO reads");
    std::printf(bad ? "FAULTS %d\n" : "ALL RIGHT\n", bad); return bad != 0;
}
