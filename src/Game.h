// DOWNHILL - the game state and frame hand-off shared by the Mac and iPhone apps.
#pragma once
#import <QuartzCore/QuartzCore.h>
#include "UI.h"
#include "FilmExport.h"

// ================================================================ the game, independent of window and GPU
struct Game {
    World* W;
    Sim sim;
    replay::Recorder reel;
    replay::Player playback;
    Mode returnMode = M_RESULTS;
    bool autoReplay = true;
    void restore() {
        reel.restoreTracks(sim);
        mode = returnMode;
        modeT = 0;
        open = 0;
        spaceBlock = true;
        playback = replay::Player{};
    }
    void watch() {
        if (!reel.best || mode == M_TITLE || mode == M_REPLAY)
            return;
        if (mode == M_RIDE) {
            if (sim.phase != RIDE)
                return;
            pause();
        }
        returnMode = mode == M_PAUSE ? M_PAUSE : M_RESULTS;
        playback.begin(W, reel.best);
        mode = M_REPLAY;
        modeT = 0;
        hudA = pauseA = resA = titleA = 0;
    }
    CamRig cam;
    Mode mode = M_TITLE;
    Best best;
    bool showHUD = true, muted = false, firstRun = true, spaceBlock = true, scored = false;
    Input in;
    double acc = 0, wall = 0;
    float alpha = 1, modeT = 0, hudA = 0, pauseA = 0, titleA = 1, resA = 0, open = 0;
    Body body{};
    Pulse heard; // what the last tick did, for the sound
    void boot(World* w) {
        W = w;
        sim.reset(w);
        body = sim.cur;
        cam.update(*W, sim, body, .016f, 0, true);
    }
    void go(bool snap) {
        reel.reset();
        playback = replay::Player{};
        if (sim.phase != READY) {
            sim.reset(W);
            open = 0;
        }
        sim.start();
        mode = M_RIDE;
        modeT = 0;
        spaceBlock = true;
        scored = false;
        acc = 0;
        if (snap) {
            body = sim.cur;
            cam.update(*W, sim, body, .016f, (float)wall, true);
        }
    }
    void restart() {
        sim.reset(W);
        go(true);
        open = 0;
        pauseA = resA = 0;
        firstRun = false;
    }
    void act(Act a) {
        if (a == A_WATCH)
            watch();
        else if (a == A_SKIP && mode == M_REPLAY)
            restore();
        else if (a == A_START) {
            if (mode == M_TITLE)
                go(false);
            else if (mode == M_RESULTS)
                restart();
        } else if (a == A_RESUME) {
            if (mode == M_PAUSE) {
                mode = M_RIDE;
                spaceBlock = true;
            }
        } else if (a == A_RESTART) {
            if (mode != M_TITLE)
                restart();
        } else if (a == A_MUTE)
            muted = !muted;
    }
    void pause() {
        if (mode == M_REPLAY) {
            restore();
            return;
        }
        if (mode == M_RIDE && sim.phase == RIDE) {
            mode = M_PAUSE;
            // Losing the device or focus while crouched must not launch a jump on resume.
            sim.prevJump = false;
            sim.load = 0;
            sim.flipAsk = 0;
        }
    }
    // Leave the run and go back to the title at the top of the mountain.
    void home() {
        reel.reset();
        playback = replay::Player{};
        mode = M_TITLE;
        returnMode = M_RESULTS;
        modeT = open = 0;
        acc = 0;
        spaceBlock = true;
        scored = false;
        hudA = pauseA = resA = 0;
        cam = CamRig{};
        boot(W);
    }
    // returns true once per run, on the tick the score becomes final: a quick restart after the line still keeps a best
    bool tick(float dt, const Input& raw) {
        dt = mn(dt, .1f);
        if (mode == M_REPLAY) {
            heard = Pulse();
            modeT += dt;
            if (modeT >= playback.clip->duration())
                restore();
            else
                playback.seek(modeT);
            return false;
        }
        in = raw;
        if (spaceBlock) {
            if (!raw.jump)
                spaceBlock = false;
            in.jump = false;
        }
        bool done = false;
        heard = Pulse();
        modeT += dt;
        open = mn(1, open + dt * 2.4f);
        if (mode != M_PAUSE) {
            wall += dt;
            acc += dt;
            while (acc >= Sim::DT) {
                const size_t stamps = sim.stamps.size();
                const int respawns = sim.respawns;
                sim.step(in);
                if (sim.respawns != respawns)
                    sim.stamps.clear();
                if (mode == M_RIDE)
                    reel.record(sim, stamps);
                acc -= Sim::DT;
            }
            alpha = (float)(acc / Sim::DT);
            body = blend(sim.prev, sim.cur, alpha);
            cam.update(*W, sim, body, dt, (float)std::fmod(wall, 4096),
                       sim.trailReset && sim.phase == RIDE && sim.respawns > 0 && sim.fade > .8f);
            heard = sim.pulse;
            sim.pulse = Pulse();
            if (sim.phase == DONE && !scored)
                scored = done = true;
            if (mode == M_RIDE && sim.phase == DONE && sim.doneT > 2.1f) {
                mode = M_RESULTS;
                modeT = 0;
                if (autoReplay && reel.best)
                    watch();
            }
        }
        auto to = [&](float& a, bool on, float k) { a += ((on ? 1.f : 0.f) - a) * (1 - std::exp(-k * dt)); };
        to(titleA, mode == M_TITLE, 5);
        to(hudA, mode == M_RIDE, 5);
        to(pauseA, mode == M_PAUSE, 14);
        to(resA, mode == M_RESULTS, 5);
        return done;
    }
    double simT() const { return sim.time - (1 - alpha) * Sim::DT; }
    float fade() const { return ss(0, 1, open) * (1 - .92f * ss(0, 1, sim.fade)); }
    void draw(UI& ui, int w, int h, float mx_, float my_) {
        ui.begin(w, h, mx_, my_);
        if (mode == M_REPLAY) {
            ui.playing(playback.clip->title, modeT, playback.clip->duration());
            return;
        }
        if (titleA > .01f)
            ui.title(titleA, best, mode == M_TITLE ? modeT : 9);
        if (showHUD && hudA > .01f)
            ui.hud(sim, hudA, firstRun, cam.out);
        if (resA > .01f)
            ui.results(sim, resA, mode == M_RESULTS ? modeT : 9, best);
        if (pauseA > .01f)
            ui.pause(pauseA, muted);
        if (reel.best && (mode == M_PAUSE || mode == M_RESULTS))
            ui.clipActions(mode == M_PAUSE ? pauseA : resA * ss(.8f, 1.2f, modeT));
    }
    // The camera is framed for a wide window. Narrow the field on squarer and upright screens so the rider keeps their size.
    Cam lens(float aspect) const {
        Cam c = cam.out;
        c.tanH *= std::clamp(aspect / 1.5f, .62f, 1.f);
        return c;
    }
    void render(Renderer& r, id<MTLCommandBuffer> cb, id<MTLTexture> target, const UIBatch& ui) {
        if (mode == M_REPLAY)
            playback.draw(r, cb, target, ui);
        else
            r.frame(cb, target, sim, body, lens(float(target.width) / target.height), simT(), wall, fade(), ui);
    }
};

// ================================================================ handing frames to the GPU
struct Took {
    float gpu = -1, turn = -1;
};
// Never waits. Turnaround runs from commit (or the end of our previous frame) to completion, so it counts time lost to other work on the GPU.
static void submit(Renderer& R, id<MTLCommandBuffer> cb, id<CAMetalDrawable> dr, Took* rec) {
    Renderer* r = &R;
    if (dr)
        [cb presentDrawable:dr];
    const double t0 = CACurrentMediaTime();
    r->busy.fetch_add(1);
    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
      const double s = c.GPUStartTime, e = c.GPUEndTime;
      if (c.status == MTLCommandBufferStatusError) {
          if (!r->lost.exchange(true))
              fprintf(stderr, "GPU: %s\n", c.error.localizedDescription.UTF8String);
      } else if (e > 0) {
          const double p = r->lastEnd.exchange(e);
          const float g = (float)((e - s) * 1000), t = (float)((e - std::max(t0, p)) * 1000);
          r->gpuMs.store(g);
          r->turnMs.store(t);
          if (rec) {
              rec->gpu = g;
              rec->turn = t;
          }
      }
      r->done.fetch_add(1);
      r->busy.fetch_sub(1);
    }];
    [cb commit];
}
// A slow frame must not force every subsequent frame to wait for the next display tick.
// Keep one frame queued at most. Input and simulation still advance if both slots are busy.
static bool roomFor(const Renderer& R) {
    return R.busy.load() < 2;
}
