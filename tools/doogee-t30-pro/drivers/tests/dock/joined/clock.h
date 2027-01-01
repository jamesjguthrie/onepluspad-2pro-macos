// SPDX-License-Identifier: BSD-2-Clause-Patent
// Made-up time for real threads: exactly one runs at any moment, and it goes on until it sleeps; then the one whose time comes first goes on, and the clock jumps there. So DockGlue.h and the service run unchanged,
// hours take seconds, and the same seed gives the same run. What it can not find: two processors at once (../glue.cpp does that, in real time).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <semaphore>
#include <thread>
#include <vector>
struct Ended {};      // thrown in a task that has to end, wherever it sleeps
struct Task { std::binary_semaphore go{0}; uint64_t at = 0, order = 0; const void *channel = nullptr; bool done = false, dead = false, woken = false; std::thread t; };
struct Clock {
  uint64_t us = 1000000, count = 0; std::vector<std::unique_ptr<Task>> all; Task *cur;
  Clock() { all.push_back(std::make_unique<Task>()); cur = all[0].get(); }
  Task *spawn(std::function<void()> f)
  {
    all.push_back(std::make_unique<Task>()); Task *t = all.back().get(); t->at = us; t->order = ++count;
    t->t = std::thread([this, t, f] { t->go.acquire(); try { if (!t->dead) f(); } catch (Ended) {} t->done = true; next(t); }); return t;
  }
  void next(Task *me)
  {
    Task *n = nullptr; for (auto &t : all) if (!t->done && (!n || t->at < n->at || (t->at == n->at && t->order < n->order))) n = t.get();
    if (n->at > us) us = n->at;
    if (n == me) return;
    cur = n; const bool over = me->done; n->go.release(); if (!over) me->go.acquire();
  }
  void sleep(uint64_t n) { Task *me = cur; me->at = us + n; me->order = ++count; next(me); if (me->dead) throw Ended(); }
  bool wait(const void *channel, uint64_t until) { Task *me = cur; me->channel = channel; me->woken = false; me->at = until; me->order = ++count; next(me); me->channel = nullptr; if (me->dead) throw Ended(); return me->woken; }      // false: the time is over
  void wake(const void *channel) { for (auto &t : all) if (!t->done && t->channel == channel) { t->channel = nullptr; t->woken = true; t->at = us; t->order = ++count; } }
  void end(Task *t)      // from the main task
  {
    if (!t) return;
    t->dead = true; t->channel = nullptr; if (!t->done) { t->at = us; t->order = ++count; } while (!t->done) sleep(1);
    t->t.join(); for (size_t i = 0; i < all.size(); i++) if (all[i].get() == t) { all.erase(all.begin() + long(i)); break; }
  }
};
