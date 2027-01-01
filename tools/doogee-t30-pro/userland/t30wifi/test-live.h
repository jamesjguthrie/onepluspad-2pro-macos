// SPDX-License-Identifier: BSD-2-Clause-Patent
// test-live.h   part of test.cpp: the real t30wifid in its dry mode. Everything lies in one folder; the programs it calls there are copies of the test itself.
#ifndef T30WIFI_TEST_LIVE_H
#define T30WIFI_TEST_LIVE_H
static std::string slurp(const std::string &p) { std::string s; if (FILE *f = fopen(p.c_str(), "r")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n); fclose(f); } return s; }
static void spill(const std::string &p, const std::string &t) { const std::string n = p + ".t" + std::to_string(getpid()); if (FILE *f = fopen(n.c_str(), "w")) { fwrite(t.data(), 1, t.size(), f); fclose(f); rename(n.c_str(), p.c_str()); } }
static bool there(const std::string &p) { struct stat s; return !lstat(p.c_str(), &s); }
static uint64_t clockNow() { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

// The driver in files: DIR/k holds its state, DIR/link the line the kernel would give.
static int driver(const std::string &d, const std::string &what)
{
  const int lock = open((d + "/k.lock").c_str(), O_RDWR | O_CREAT, 0600); if (flock(lock, what == "input" ? LOCK_EX | LOCK_NB : LOCK_EX)) return 0;      // nothing comes in while a command is at work
  static const char *const name[] = { "off", "radio", "firmware", "ready", "associated", "connected" };
  int st = 0, mem = 0, chip = 0; unsigned long long gen = 0, lost = 0, reason = 0, in = 0; sscanf(slurp(d + "/k").c_str(), "%d %d %d %llu %llu %llu %llu", &st, &mem, &chip, &gen, &lost, &reason, &in);
  auto put = [&](int busy) {
    char b[300]; snprintf(b, sizeof(b), "%d %d %d %llu %llu %llu %llu\n", st, mem, chip, gen, lost, reason, in); spill(d + "/k", b);
    snprintf(b, sizeof(b), "v1 %s gen=%llu lost=%llu reason=%llu in=%llu out=0 freed=0 dropped=0 undec=0 nack=0 chan=44 dbm=-50 left=%d busy=%d\n", name[st], gen, lost, reason, in, st ? 1000 : 0, busy); spill(d + "/link", b);
  };
  int e = 0;
  if (what == "input") in++;
  else if (what == "lose") { if (st > 3) { st = 3; lost++; reason = 4; } }
  else if (what == "start") { st = mem = chip = 0; gen = lost = reason = in = 0; }
  else {
    const int c = atoi(what.c_str());
    if (FILE *f = fopen((d + "/commands").c_str(), "a")) { fprintf(f, "%d%s ", c, c >= 2 && c <= 5 && !there(d + "/private/var/t30wifi/trying") ? "UNGUARDED" : ""); fclose(f); }
    if (c != 8 && there(d + "/slow" + what)) { put(1); sleep(30); }
    if (c == 0) st = 0;
    else if (c == 11) mem = 1;
    else if (c == 2) { if (!mem) e = EPERM; else chip = 1; }
    else if (c == 3) { if (!chip || st) e = EPERM; else st = 1; }
    else if (c == 4) { if (st != 1) e = EPERM; else st = 2; }
    else if (c == 5) { if (st != 2) e = EPERM; else st = 3; }
    else if (c == 6) {
      const int s = open((d + "/supplicant.lock").c_str(), O_RDWR | O_CREAT, 0600); const bool alone = !flock(s, LOCK_EX | LOCK_NB); close(s);
      if (st != 3) e = EPERM; else if (there(d + "/away")) e = ENETUNREACH; else { gen++; st = alone ? 4 : 5; }
    } else if (c == 7) { if (st < 3) e = EPERM; else st = 3; }
    else if (c == 8) { if (st < 4) e = EPERM; }
    else e = EINVAL;
  }
  put(0);
  return e;
}
static int role(const char *name, int argc, char **argv)
{
  std::string d = argv[0]; d = d.substr(0, d.rfind('/') == std::string::npos ? 0 : d.rfind('/'));
  if (!strcmp(name, "driver")) return argc == 2 ? driver(d, argv[1]) : 64;
  if (!strcmp(name, "t30supplicant")) {
    d = d.substr(0, d.size() - strlen("/private/var/t30wifi")); const int s = open((d + "/supplicant.lock").c_str(), O_RDWR | O_CREAT, 0600); flock(s, LOCK_EX | LOCK_NB);
    printf("begins with %d arguments%s\n", argc - 1, argc == 3 && !strcmp(argv[1], "--profile") && there(argv[2]) ? ", good" : ""); fflush(stdout);
    if (there(d + "/dies")) { return 3; }
    for (;;) pause();
  }
  if (!strcmp(name, "ipconfig")) {
    if (there(d + "/hangs")) { spill(d + "/hanging", ""); for (;;) pause(); }
    if (argc > 3 && !strcmp(argv[1], "getoption")) { if (!there(d + "/router")) return 1; puts("192.0.2.1"); return 0; }
    if (argc == 4 && !strcmp(argv[1], "set") && !strcmp(argv[2], "en1") && !strcmp(argv[3], "DHCP")) { if (FILE *f = fopen((d + "/dhcp").c_str(), "a")) { fputs("x", f); fclose(f); } return 0; }
    return 64;
  }
  if (!strcmp(name, "ping")) { if (FILE *f = fopen((d + "/pinged").c_str(), "a")) { fputs("x", f); fclose(f); } if (there(d + "/router") && !there(d + "/silent")) return 0; usleep(60000); return 2; }
  return -1;
}

struct Live {
  std::string d, binary, keep, status, log; pid_t pid = 0; uint64_t input = 0; int fast = 20;
  std::string field(const char *k) const { const std::string s = "\n" + slurp(status), n = std::string("\n") + k + "="; const size_t a = s.find(n); return a == std::string::npos ? "" : s.substr(a + n.size(), s.find('\n', a + 1) - a - n.size()); }
  std::string commands() const { return slurp(d + "/commands"); }
  void clear() { unlink((d + "/commands").c_str()); }
  int call(std::vector<std::string> a, const char *out = nullptr)
  {
    std::vector<char *> v; for (auto &x : a) v.push_back(x.data()); v.push_back(nullptr); int s = 0;
    const pid_t p = fork(); if (!p) { const int f = open(out ? (d + "/" + out).c_str() : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0600); dup2(f, 1); execv(v[0], v.data()); _exit(127); }
    waitpid(p, &s, 0); return WIFEXITED(s) ? WEXITSTATUS(s) : -1;
  }
  int cli(const char *what, const char *out = nullptr) { return call({ d + "/t30wifi", what, "--dry", d }, out); }      // under the link's name
  void start(const char *after = "10")
  {
    pid = fork();
    if (!pid) { setpgid(0, 0); const int f = open((d + "/stderr").c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600); dup2(f, 2); execl(binary.c_str(), "t30wifid", "run", "--dry", d.c_str(), "--fast", std::to_string(fast).c_str(), "--after", after, nullptr); _exit(127); }
  }
  bool until(std::function<bool()> f, double seconds)      // real ones
  {
    const uint64_t end = clockNow() + uint64_t(seconds * 1e9);
    for (;;) { if (f()) return true; if (clockNow() > end) return false; if (clockNow() - input > 500000000 && !there(d + "/silent")) { input = clockNow(); call({ d + "/driver", "input" }); } usleep(10000); }
  }
  bool state(const char *s, double seconds) { return until([&] { return field("state") == s; }, seconds); }
  double end(int signal) { const uint64_t t = clockNow(); int s = 0; kill(pid, signal); waitpid(pid, &s, 0); ended = s; pid = 0; return double(clockNow() - t) / 1e9; }
  int ended = 0;
  std::vector<pid_t> supplicants() const { std::vector<pid_t> l(8192), r; const int n = proc_listallpids(l.data(), int(l.size() * sizeof(pid_t))); char b[PROC_PIDPATHINFO_MAXSIZE]; for (int i = 0; i < n; i++) if (l[size_t(i)] > 0 && proc_pidpath(l[size_t(i)], b, sizeof(b)) > 0 && keep + "/t30supplicant" == b) r.push_back(l[size_t(i)]); return r; }
  void killAll() { for (pid_t p : supplicants()) kill(p, SIGKILL); until([&] { return supplicants().empty(); }, 2); }
  void boot(const char *name, long long seconds, uint64_t ago) { spill(d + "/boot", std::string(name) + " " + std::to_string(seconds) + " " + std::to_string(clockNow() - ago) + "\n"); }      // ago: ns since the start
  int files() const { return proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0) / int(sizeof(proc_fdinfo)); }
  static mode_t mode(const std::string &p) { struct stat s; return lstat(p.c_str(), &s) ? 0 : s.st_mode & 07777; }
  static long size(const std::string &p) { struct stat s; return lstat(p.c_str(), &s) ? -1 : long(s.st_size); }
};

static int live(const char *dir, const char *binary)
{
  Live l; l.d = dir; l.binary = binary; l.keep = l.d + "/private/var/t30wifi"; l.status = l.d + "/private/var/run/t30wifi.status"; l.log = l.d + "/private/var/log/t30wifi.log"; group = "live";
  for (const char *p : { "/private", "/private/var", "/private/var/t30wifi", "/private/var/run", "/private/var/log" }) mkdir((l.d + p).c_str(), 0755);
  char self[PROC_PIDPATHINFO_MAXSIZE]; proc_pidpath(getpid(), self, sizeof(self)); const std::string me = slurp(self);
  for (const char *p : { "/driver", "/ipconfig", "/ping", "/private/var/t30wifi/t30supplicant" }) { spill(l.d + p, me); chmod((l.d + p).c_str(), 0755); }
  symlink(binary, (l.d + "/t30wifi").c_str());
  spill(l.keep + "/profile", "ssid=SECRETNAME\nsecurity=wpa2-psk\npsk=SECRETWORD\n"); spill(l.d + "/temperature", "2510\n"); spill(l.d + "/router", ""); spill(l.d + "/address", "");
  l.call({ l.d + "/driver", "start" }); l.boot("AAAA", 1000, 0);
  auto line = [](const char *t) { printf("  %s\n", t); fflush(stdout); };

  tellMore = [&] { std::string g = slurp(l.log); if (g.size() > 1500) g = g.substr(g.size() - 1500); printf("---- status, end of the log, commands, starts\n%s\n%s\n%s\n%s----\n", slurp(l.status).c_str(), g.c_str(), l.commands().c_str(), slurp(l.keep + "/starts").c_str()); };
  line("start, on, connected");
  CHECK(l.cli("status") == 1); const pid_t hand = fork(); if (!hand) { execl((l.keep + "/t30supplicant").c_str(), "t30supplicant", "x", nullptr); _exit(127); }
  l.until([&] { return l.supplicants().size() == 1; }, 3);
  setenv("T30WIFI_TRACE", (l.d + "/trace").c_str(), 1); l.start("120"); unsetenv("T30WIFI_TRACE"); CHECK(l.state("off", 3)); CHECK(l.field("want") == "no"); CHECK(l.cli("on") == 0); CHECK(l.state("waiting", 2)); CHECK(l.field("want") == "yes"); CHECK(atoll(l.field("next").c_str()) > time(nullptr));
  CHECK(l.commands().empty()); CHECK(l.state("connected", 15)); CHECK(l.commands().find("11 2 3 4 5 6 ") == 0); CHECK(there(l.keep + "/trying")); CHECK(slurp(l.d + "/minutes") == "20\n");
  { // the guard before the first command: its bytes, then its NAME, are flushed out of the flash's own cache
    const std::string t = slurp(l.d + "/trace"); const size_t name = t.find("rename trying\n"), first = t.find("spawn driver\n"); CHECK(name != std::string::npos && first != std::string::npos && name < first); CHECK(t.rfind("full trying.new\n", name) != std::string::npos); const size_t folder = t.find("full t30wifi\n", name); CHECK(folder != std::string::npos && folder < first); }
  int s = 0; CHECK(l.until([&] { return waitpid(hand, &s, WNOHANG) == hand; }, 3) && WIFSIGNALED(s)); kill(hand, SIGKILL); CHECK(l.supplicants().size() == 1);      // the one started by hand is gone, ours runs
  CHECK(slurp(l.keep + "/supplicant.log").find("begins with 2 arguments, good") != std::string::npos);
  CHECK(l.mode(l.status) == 0644); CHECK(l.mode(l.keep + "/starts") == 0600); CHECK(l.mode(l.keep + "/supplicant.log") == 0600); CHECK(l.field("temperature") == "25.10"); CHECK(l.field("address") == "yes"); CHECK(l.field("link").find("v1 connected gen=1") == 0); CHECK(l.field("tries") == "1" || l.field("tries") == "0");
  CHECK(llabs(atoll(l.field("since").c_str()) - time(nullptr)) < 60); CHECK(l.cli("status") == 0); CHECK(l.call({ binary, "run", "--dry", l.d }) == 75); CHECK(l.call({ binary, "maybe" }) == 64); CHECK(l.call({ binary, "status", "--fast", "20" }) == 64);

  CHECK(l.until([&] { return !there(l.keep + "/trying"); }, 5));      // connected for a minute
  line("the supplicant is killed"); usleep(300000); const pid_t was = l.supplicants().empty() ? 0 : l.supplicants()[0]; kill(was, SIGKILL); CHECK(l.until([&] { const auto n = l.supplicants(); return n.size() == 1 && n[0] != was; }, 2)); CHECK(slurp(l.log).find("the supplicant ended by itself (signal 9)") != std::string::npos);
  line("lost, silent, no address"); usleep(3200000); CHECK(l.commands().find(" 8 ") != std::string::npos); l.clear(); l.call({ l.d + "/driver", "lose" }); CHECK(l.until([&] { return l.commands().find("6 ") != std::string::npos; }, 1)); CHECK(l.state("connected", 2));
  spill(l.d + "/silent", ""); l.clear(); unlink((l.d + "/pinged").c_str()); CHECK(l.until([&] { return l.commands().find("7 6 ") != std::string::npos; }, 8)); CHECK(slurp(l.d + "/pinged") == "xxx"); unlink((l.d + "/silent").c_str());
  CHECK(!there(l.d + "/dhcp")); unlink((l.d + "/address").c_str()); l.call({ l.d + "/driver", "lose" }); CHECK(l.until([&] { return there(l.d + "/dhcp"); }, 4)); usleep(1500000); CHECK(slurp(l.d + "/dhcp") == "x"); CHECK(l.field("address") == "no"); spill(l.d + "/address", "");
  line("temperature"); unlink((l.d + "/temperature").c_str()); CHECK(l.until([&] { return l.field("temperature") == "unknown"; }, 3)); CHECK(l.field("state") == "connected"); spill(l.d + "/temperature", "4507\n"); CHECK(l.state("hot", 3)); CHECK(slurp(l.d + "/link").find("v1 off ") == 0); CHECK(l.supplicants().empty()); spill(l.d + "/temperature", "3990\n"); CHECK(l.state("connected", 15));

  auto secret = [&] { for (const std::string &p : { l.log, l.log + ".1", l.status, l.keep + "/starts", l.d + "/stderr", l.d + "/said" }) { const std::string x = slurp(p); CHECK(x.find("SECRET") == std::string::npos); CHECK(x.find("192.0.2") == std::string::npos); } };
  secret();      // before the old log is written over

  line("logs"); const int filesBefore = l.files(); spill(l.log, std::string(256 * 1024, 'a') + "\n"); l.call({ l.d + "/driver", "lose" }); CHECK(l.until([&] { return there(l.log + ".1"); }, 3)); CHECK(l.size(l.log) < 4096 && l.size(l.log + ".1") >= 256 * 1024);
  l.state("connected", 3); { FILE *f = fopen((l.keep + "/supplicant.log").c_str(), "a"); const std::string b(300 * 1024, 'b'); fwrite(b.data(), 1, b.size(), f); fclose(f); } CHECK(l.until([&] { return l.size(l.keep + "/supplicant.log") < 1000; }, 6));
  spill(l.log, std::string(256 * 1024, 'c') + "\n"); l.call({ l.d + "/driver", "lose" }); CHECK(l.until([&] { return l.size(l.log) < 4096; }, 3)); CHECK(slurp(l.log + ".1")[0] == 'c'); CHECK(!there(l.log + ".2")); l.state("connected", 3);
  for (int i = 0; i < 5; i++) { l.call({ l.d + "/driver", "lose" }); l.until([&] { return l.field("state") != "connected"; }, 1); l.state("connected", 20); } usleep(200000); CHECK(l.files() <= filesBefore + 1); { pid_t kids[64]; CHECK(proc_listchildpids(l.pid, kids, sizeof(kids)) <= 2); }

  line("the service is killed and comes again; and ends as asked"); l.clear(); l.end(SIGKILL); l.start(); usleep(1000000); CHECK(l.state("connected", 2)); CHECK(l.commands().find("3 ") == std::string::npos); CHECK(l.end(SIGTERM) < 1); CHECK(WIFEXITED(l.ended) && WEXITSTATUS(l.ended) == 0); CHECK(slurp(l.d + "/link").find("v1 connected") == 0);
  line("off"); unlink(l.status.c_str()); l.start(); CHECK(l.state("connected", 5)); CHECK(l.cli("off") == 0); const uint64_t t = clockNow(); CHECK(l.until([&] { return slurp(l.d + "/link").find("v1 off ") == 0; }, 2)); CHECK(clockNow() - t < 1500000000); CHECK(l.state("off", 2)); CHECK(l.until([&] { return l.supplicants().empty(); }, 2)); CHECK(!there(l.keep + "/on"));
  { l.fast = 1; l.end(SIGTERM); l.start("0"); l.cli("on"); CHECK(l.state("connected", 20)); l.cli("off"); CHECK(l.until([&] { return slurp(l.d + "/link").find("v1 off ") == 0; }, 2.1)); l.fast = 20; }      // the 2 seconds in real time

  line("SIGTERM while a command is at work"); spill(l.d + "/slow4", ""); l.end(SIGTERM); l.start("0"); l.cli("on"); CHECK(l.until([&] { return l.commands().find("4 ", l.commands().size() - 3) != std::string::npos; }, 5)); usleep(100000); CHECK(there(l.keep + "/trying")); CHECK(l.mode(l.keep + "/trying") == 0600); CHECK(l.end(SIGTERM) < 4); CHECK(WIFEXITED(l.ended)); CHECK(slurp(l.keep + "/trying").find("\nended\n") != std::string::npos); l.call({ "/usr/bin/pkill", "-9", "-f", "^" + l.d + "/driver" });
  line("the next start of macOS after that tries once more, and says so"); unlink((l.d + "/slow4").c_str()); l.killAll(); l.call({ l.d + "/driver", "start" }); l.boot("ABAB", 1500, 500000000); l.start("0"); CHECK(l.state("connected", 10)); CHECK(slurp(l.log).find("was at work") != std::string::npos); l.end(SIGTERM); CHECK(!there(l.keep + "/trying")); spill(l.d + "/slow4", "");
  line("off while ipconfig hangs"); l.killAll(); unlink((l.d + "/slow4").c_str()); unlink((l.d + "/address").c_str()); spill(l.d + "/hangs", "");
  for (int silence = 0; silence < 2; silence++) {      // the request for DHCP; the question for the router
    if (silence) { spill(l.d + "/address", ""); spill(l.d + "/silent", ""); } unlink((l.d + "/hanging").c_str()); l.start("0"); l.cli("on"); CHECK(l.until([&] { return there(l.d + "/hanging"); }, 20)); l.cli("off"); const uint64_t off = clockNow(); CHECK(l.until([&] { return slurp(l.d + "/link").find("v1 off ") == 0; }, 5)); const double took = double(clockNow() - off) / 1e9; CHECK(took < 2); printf("    off after %.2f s\n", took); l.end(SIGTERM); }
  for (const char *f : { "/hangs", "/silent" }) unlink((l.d + f).c_str()); l.cli("on");
  line("hot, and the service anew; another network"); spill(l.d + "/temperature", "4600\n"); l.start("0"); CHECK(l.state("hot", 5)); spill(l.d + "/temperature", "4400\n"); l.until([&] { return l.field("temperature") == "44.00"; }, 5); l.end(SIGTERM); l.clear(); l.start("0"); usleep(1500000); CHECK(l.field("state") == "hot"); CHECK(l.commands().empty()); spill(l.d + "/temperature", "2510\n"); CHECK(l.state("connected", 15));
  l.clear(); l.cli("on"); usleep(700000); CHECK(l.commands().find("7 ") == std::string::npos); spill(l.keep + "/profile", "ssid=SECRETOTHER\nsecurity=wpa2-psk\npsk=SECRETWORD\n"); CHECK(l.until([&] { return l.commands().find("7 6 ") != std::string::npos; }, 3)); CHECK(l.state("connected", 3)); l.end(SIGTERM); spill(l.d + "/slow4", "");

  line("freeze in a start-up"); l.killAll(); l.call({ l.d + "/driver", "start" }); l.boot("BBBB", 2000, 500000000); l.start("0"); CHECK(l.until([&] { return there(l.keep + "/trying") && l.commands().size() > 4 && l.commands().substr(l.commands().size() - 2) == "4 "; }, 5)); l.end(SIGKILL); l.call({ "/usr/bin/pkill", "-9", "-f", "^" + l.d + "/driver" }); unlink((l.d + "/slow4").c_str()); CHECK(there(l.keep + "/trying")); const std::string trying = slurp(l.keep + "/trying");
  l.killAll(); l.call({ l.d + "/driver", "start" }); l.clear(); l.boot("CCCC", 3000, 1000000000); l.start("0"); CHECK(l.state("frozen-guard", 3)); usleep(1500000); CHECK(l.commands().empty()); l.end(SIGTERM); CHECK(slurp(l.keep + "/trying") == trying); l.start("0"); usleep(700000); CHECK(l.field("state") == "frozen-guard"); CHECK(l.commands().empty());
  CHECK(l.cli("on", "said") == 0); CHECK(slurp(l.d + "/said").find("froze") != std::string::npos); CHECK(l.state("connected", 10)); CHECK(l.until([&] { return !there(l.keep + "/trying"); }, 5)); l.end(SIGKILL);
  line("the same start, but the clock was set"); spill(l.keep + "/trying", "v1 boottime=3000 start=CCCC at=1000\n"); spill(l.d + "/boot", "CCCC 999999 " + slurp(l.d + "/boot").substr(10)); l.start("0"); CHECK(l.until([&] { return !there(l.keep + "/trying"); }, 6)); CHECK(l.state("connected", 3)); l.end(SIGKILL);
  line("a start without a name, the boot time decides; an earlier clock; a broken file"); l.killAll(); spill(l.keep + "/trying", "v1 boottime=3000 start=- at=1000\n"); l.boot("-", 3001, 90000000000ull); l.start("0"); CHECK(l.state("frozen-guard", 3)); l.end(SIGTERM); l.boot("-", 3000, 90000000000ull); l.start("0"); CHECK(l.state("connected", 5)); l.end(SIGTERM);
  spill(l.keep + "/trying", "v1 boottime=3000 start=DDDD at=99999999\n"); l.boot("DDDD", 3000, 1000000000); l.start("0"); CHECK(l.state("frozen-guard", 3)); l.end(SIGTERM); spill(l.keep + "/trying", ""); l.start("0"); usleep(500000); CHECK(l.field("state") == "frozen-guard"); l.end(SIGTERM); unlink((l.keep + "/trying").c_str());

  line("the supplicant dies at once; the link is gone"); l.killAll(); spill(l.d + "/dies", ""); l.start("0"); usleep(2500000); CHECK(l.field("state") == "connected"); { long n = 0; const std::string g = slurp(l.log); for (size_t at = 0; (at = g.find("ended by itself (code 3)", at)) != std::string::npos; at++) n++; CHECK(n >= 2 && n < 12); } unlink((l.d + "/dies").c_str());
  spill(l.d + "/silent", ""); rename((l.d + "/link").c_str(), (l.d + "/link.away").c_str()); CHECK(l.state("trouble", 2)); CHECK(l.field("why") == "no-kernel-part"); l.end(SIGTERM);

  line("nothing secret, nothing unexpected"); CHECK(slurp(l.d + "/commands").find("UNGUARDED") == std::string::npos);
  secret();
  CHECK(slurp(l.d + "/stderr").empty()); if (!slurp(l.d + "/stderr").empty()) printf("%s\n", slurp(l.d + "/stderr").substr(0, 3000).c_str());
  l.killAll(); printf("live: %ld checks, %ld wrong\n", checks, wrong);
  return wrong != 0;
}
#endif
