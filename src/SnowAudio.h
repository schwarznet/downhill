// DOWNHILL, live.
//
// Real-time counterpart of the film score. Every sound is synthesized here:
// filtered turbulence, travelled-distance snow texture, stick-slip fractures
// and short damped grains. No samples, loops, files, network or input device.
//
// Threads: start / stop / update belong to the main thread. The render
// callback only reads atomics and a lock-free event ring, and works entirely
// in storage allocated by the constructor.
//
// Link: AudioToolbox.
#pragma once

#include <AudioToolbox/AudioToolbox.h>
#include <TargetConditionals.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <thread>

namespace snowaudio_detail {

constexpr double kRate = 48000.;
constexpr double kDt = 1. / kRate;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 2. * kPi;
constexpr int kBlock = 32; // control interval, 0.67 ms
constexpr double kStep = kBlock * kDt;

inline double sq(double x) {
    return x * x;
}
inline double bound(double x, double lo, double hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}
inline double ease(double x) {
    x = bound(x, 0., 1.);
    return x * x * (3. - 2. * x);
}
inline double fade(double t, double a, double b) {
    return ease((t - a) / (b - a));
}
inline double mix(double a, double b, double p) {
    return a + (b - a) * p;
}
inline double window(double t, double in, double out, double rise, double decay) {
    return fade(t, in - rise, in) * fade(t, out + decay, out);
}
inline double pole(double hz) {
    return 1. - std::exp(-kTau * kDt * hz);
}
// Smoothing coefficient for a time constant, at the control rate.
inline double lag(double secs) {
    return 1. - std::exp(-kStep / secs);
}

struct Rng {
    uint32_t state = 0x7c814c52u;
    Rng() = default;
    explicit Rng(uint32_t s) : state(s ? s : 1u) {}
    uint32_t bits() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    double next() { return (bits() + .5) * (1. / 4294967296.); }
    double bipolar() { return 2. * next() - 1.; }
    double noise() { return bipolar() * 1.732050807568877; } // unit variance
    double range(double a, double b) { return mix(a, b, next()); }
    double logrange(double a, double b) { return a * std::pow(b / a, next()); }
};

struct Stereo {
    double l = 0., r = 0.;
    Stereo operator+(Stereo x) const { return {l + x.l, r + x.r}; }
    Stereo operator*(double k) const { return {l * k, r * k}; }
    Stereo& operator+=(Stereo x) {
        l += x.l;
        r += x.r;
        return *this;
    }
};
inline Stereo pan(double x, double side) {
    const double p = bound(side, -1., 1.);
    return {x * std::sqrt(1. - p), x * std::sqrt(1. + p)};
}

// Smooth random curve. Driven by velocity it becomes a texture in metres.
struct Drift {
    double a, b, x, step;
    Drift(Rng& r, double hz) : a(r.bipolar()), b(r.bipolar()), x(r.next()), step(hz * kDt) {}
    double tick(Rng& r, double velocity = 1.) {
        x += velocity * step;
        if (x >= 1.) {
            x -= std::floor(x);
            a = b;
            b = r.bipolar();
        }
        return mix(a, b, x * x * (3. - 2. * x));
    }
};

struct One {
    double y = 0.;
    double low(double x, double g) { return y += (x - y) * g; }
    double high(double x, double g) { return x - low(x, g); }
};

// Removes the staircase from values computed at the control rate.
struct Glide {
    double y = 0., target = 0.;
    double tick() { return y += (target - y) * .0118; }
};

struct Svf {
    double a1 = 0., a2 = 0., a3 = 0., k = 1., c1 = 0., c2 = 0.;
    void tune(double hz, double q) {
        const double g = std::tan(kPi * kDt * bound(hz, 16., 19000.));
        k = 1. / q;
        a1 = 1. / (1. + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    double band(double in) {
        double b, l;
        run(in, b, l);
        return k * b;
    }
    double high(double in) {
        double b, l;
        run(in, b, l);
        return in - l - k * b;
    }
    void run(double in, double& b, double& l) {
        const double x = in - c2;
        b = a1 * c1 + a2 * x;
        l = c2 + a2 * c1 + a3 * x;
        c1 = 2. * b - c1;
        c2 = 2. * l - c2;
    }
    void clear() { c1 = c2 = 0.; }
};

// Bandpass normalized to unit output power for unit-variance noise.
struct Band : Svf {
    double norm = 1.;
    Band() { retune(1000., 1.); }
    Band(double hz, double q) { retune(hz, q); }
    void retune(double hz, double q) {
        hz = bound(hz, 16., 19000.);
        tune(hz, q);
        norm = std::sqrt(1. + q / (kPi * kDt * hz));
    }
    double operator()(double x) { return norm * band(x); }
};

struct Resonator {
    double a = 0., b = 0., c = 0., y = 0., z = 0.;
    void set(double hz, double decay) {
        const double r = std::exp(-kDt / decay), w = kTau * kDt * bound(hz, 20., 18000.);
        a = 2. * r * std::cos(w);
        b = -r * r;
        c = std::sin(w);
        y = z = 0.;
    }
    double operator()(double impulse) {
        const double v = a * y + b * z + c * impulse;
        z = y;
        y = v;
        return v;
    }
};

// Head model: the far ear hears a slightly later and duller copy.
struct Ears {
    std::array<double, 64> line{};
    unsigned pos = 0;
    One cut;
    Stereo place(double x, double side) {
        line[pos & 63u] = x;
        side = bound(side, -.97, .97);
        const double p = std::fabs(side), delay = 22.5 * p;
        const unsigned whole = unsigned(delay);
        double far = mix(line[(pos - whole) & 63u], line[(pos - whole - 1u) & 63u], delay - whole);
        ++pos;
        far = mix(far, cut.low(far, .2715), .69 * p);
        const double n = std::sqrt(1. + p) * x, f = std::sqrt(1. - p) * far;
        return side > 0. ? Stereo{f, n} : Stereo{n, f};
    }
};

// Poisson train of tiny fractures, normalized to steady power.
struct Shot {
    double x = 0., decay, chance = .01, norm = 1.;
    explicit Shot(double duration) : decay(std::exp(-kDt / duration)) { rate(500.); }
    void rate(double perSecond) {
        chance = bound(perSecond * kDt, .0004, .92);
        norm = std::sqrt((1. - decay * decay) * 3. / chance);
    }
    double tick(Rng& r) {
        x *= decay;
        if (r.next() < chance)
            x += r.bipolar();
        return x * norm;
    }
};

// ---------------------------------------------------------------- grains

struct Grain {
    Resonator low, high;
    Band breakup;
    double env = 0., decay = 0., rough = 0., rise = 1., l = 0., r = 0.;
    int age = 0, life = 0, wait = 0;
};

struct Grains {
    static constexpr int capacity = 128;
    std::array<Grain, capacity> pool{};
    int count = 0;
    Rng r{0x7cc69731u};

    void add(double strength, double side, double hz, double life, double hard, int wait = 0) {
        if (count >= capacity || !(strength > 1e-6))
            return;
        Grain& g = pool[size_t(count++)];
        hz = bound(hz, 45., 12500.);
        g.low.set(hz * r.range(.89, 1.11), life);
        g.high.set(std::min(16500., hz * r.range(1.42, 2.36)), life * .69);
        g.breakup.retune(bound(hz * (1.39 + 2.3 * hard), 200., 11000.), .92);
        g.breakup.clear();
        g.env = 1.;
        g.decay = std::exp(-kDt / bound(life * .23, .00038, .028));
        g.rough = .42 + .5 * hard;
        g.rise = bound(15600. / hz, 2., 61.);
        const Stereo p = pan(strength, side);
        g.l = p.l;
        g.r = p.r;
        g.age = 0;
        g.life = std::max(24, int(life * 5.5 * kRate));
        g.wait = wait;
    }
    Stereo tick() {
        Stereo sum;
        for (int i = 0; i < count;) {
            Grain& g = pool[size_t(i)];
            if (g.wait > 0) {
                --g.wait;
                ++i;
                continue;
            }
            const double hit = g.age == 0 ? 1. : 0.;
            const double onset = std::min(1., (g.age + 1.) / g.rise);
            const double tone = (.77 * g.low(hit) + .49 * g.high(hit)) * onset;
            const double dust = g.breakup(r.noise()) * g.env * g.rough * std::min(1., (g.age + 1) * .25);
            g.env *= g.decay;
            const double y = .59 * tone + dust;
            sum.l += y * g.l;
            sum.r += y * g.r;
            if (++g.age >= g.life) {
                --count;
                if (i != count)
                    pool[size_t(i)] = pool[size_t(count)];
            } else
                ++i;
        }
        return sum;
    }
};

// A thinning cloud of grains, scheduled at the control rate.
struct Cloud {
    double wait = 0., age = 0., span = 0., density = 0., strength = 0.;
    double lo = 0., hi = 0., from = 0., to = 0., spread = 0., hard = 0.;
    bool active = false;
    void tick(Grains& out) {
        if (!active)
            return;
        if (wait > 0.) {
            wait -= kStep;
            return;
        }
        const double u = age / span;
        age += kStep;
        if (u >= 1.) {
            active = false;
            return;
        }
        Rng& r = out.r;
        const double rate = density * fade(u, -.02, .06) * std::pow(1. - u, 1.25);
        const int n = int(rate * kStep + r.next());
        for (int i = 0; i < n; ++i) {
            const double f = r.logrange(lo, hi);
            const double g = strength * (.08 + .92 * std::pow(r.next(), 3.2)) * (1. - .61 * u);
            const double life = bound(.0022 * std::pow(1600. / f, .57) * r.logrange(.44, 1.61), .00045, .014);
            out.add(g, mix(from, to, u) + spread * r.bipolar(), f, life, hard, int(r.next() * kBlock));
        }
    }
};

// ------------------------------------------------------------------- air

struct Wind {
    struct Zone {
        Rng r;
        double side;
        Drift breeze{r, 1.47}, bursts{r, 4.3}, flick{r, 14.5}, chop{r, 57.}, air{r, 7.1};
        Band low, buffet, wrap, slip, seam, vent, high{4850., .91};
        One pressure, flow;
        double b = 0., u = 0., h = 0.;
        Zone(uint32_t seed, double s) : r(seed), side(s) { tune(.5, 0.); }
        void tune(double v, double yaw) {
            const double d = bound(1. + .087 * b + .16 * u + .087 * h - .21 * side * yaw, .52, 1.5) * (.34 + .66 * v);
            low.retune(36. * d, .69);
            buffet.retune(79. * d, .91);
            wrap.retune(213. * d, 1.13);
            slip.retune(528. * d, 1.03);
            seam.retune(1440. * d, 1.5);
            vent.retune(2730. * d, 2.1);
        }
    };
    struct Far {
        Rng r;
        double side;
        Drift broad{r, .23}, gust{r, .83}, wander{r, .17};
        Band mouth{153., 1.14}, floor{372., .96}, needles{1850., 1.1}, top{3230., 1.}, ridge{430., 2.4};
        double w = 0.;
        Far(uint32_t seed, double s) : r(seed), side(s) {}
    };
    Zone zones[3] = {Zone{0x7c814c52u, 0.}, Zone{0x31fa5c27u, -1.}, Zone{0x5b90e1d3u, 1.}};
    Far far[2] = {Far{0x2ac60b91u, -.92}, Far{0x6e14d7a5u, .92}};
    Glide amount, body, treble, distant, hiss, yaw;
    double velocity = .4;
    const double soften = pole(455.), shade = pole(6650.);

    void control(double v, double open, double fall, double turn, double brake) {
        velocity = v;
        // Up high the near-surface buffeting thins and the valley opens.
        amount.target = 1.62 * (1. - std::exp(-.86 * std::pow(v, 1.75)));
        body.target = 1. - .4 * open;
        treble.target = (1. + .3 * open + .42 * fall) * (1. - .16 * brake);
        distant.target = .62 + 1.05 * open;
        hiss.target = .55 + .55 * open;
        yaw.target = .34 * turn;
        for (Zone& z : zones)
            z.tune(v, yaw.y);
        for (int k = 0; k < 2; ++k)
            far[k].ridge.retune(430. * std::pow(2., .62 * far[k].w) * (1. + .16 * open), 2.4);
    }
    Stereo tick() {
        const double g = amount.tick(), lowGain = body.tick(), highGain = treble.tick();
        const double away = distant.tick(), airy = hiss.tick(), y = yaw.tick();
        Stereo sum;
        for (Zone& z : zones) {
            const double b = z.breeze.tick(z.r, velocity), a = z.bursts.tick(z.r, velocity);
            const double h = z.flick.tick(z.r, velocity), c = z.chop.tick(z.r, velocity);
            z.u = z.air.tick(z.r, velocity);
            z.b = b;
            z.h = h;
            const double motion = std::max(.29, 1. + .24 * b + .27 * a + .19 * h + .09 * c);
            const double n = z.r.noise(), m = z.r.noise();
            const double wave = z.pressure.low(.78 * z.low(n) + .53 * z.buffet(n) + .3 * z.wrap(n), soften);
            const double rush =
                z.flow.low(.46 * z.slip(m) + .2 * z.seam(m) + .09 * z.vent(m) + .105 * z.high(m), shade);
            const bool mid = z.side == 0.;
            const double x =
                (mid ? .92 : .57) * wave * lowGain * (.73 + .51 * motion) + (mid ? .25 : .62) * rush * highGain;
            const double near = g * motion * x * (1. + z.side * y);
            sum += pan(2.2 * std::tanh(.465 * near), z.side * .79) * .046;
        }
        for (Far& f : far) {
            const double n = f.r.noise();
            const double e = std::max(.2, .78 + .34 * f.broad.tick(f.r) + .24 * f.gust.tick(f.r));
            f.w = f.wander.tick(f.r);
            const double x = .5 * f.mouth(n) + .55 * f.floor(n) + .3 * f.ridge(n) * (1. + .5 * f.w) +
                             airy * (.33 * f.needles(n) + .19 * f.top(n));
            sum += pan(x * e * away * .0205, f.side);
        }
        return sum;
    }
};

// ----------------------------------------------------------- board on snow

struct Surface { // values shared with the contact voices
    double velocity = 0., force = 0., slip = 0., powder = 0., packed = .4;
    double turn = 0., brake = 0., speed = 0.;
};

struct Board {
    Rng r{0x965c9e49u};
    Drift duvet{r, 2.3}, groove{r, 7.6}, rib{r, 31.3}, texture{r, 98.7}, frost{r, 361.};
    Drift score{r, 14.3}, tooth{r, 67.1}, kerf{r, 133.8};
    Shot grain{.00021}, chips{.00067}, snow{.000041};
    Band under, heel, wood, edge1, edge2, edge3, tip, squeak;
    Band base{440., .78}, crumble{1670., 1.71}, tail{291., 1.1};
    Band ploughL{270., .9}, ploughR{310., .9}, shearL{900., 1.}, shearR{1040., 1.};
    Band gritL{2500., 1.}, gritR{2850., 1.};
    One water, block;
    Ears nose, foot, trailing;
    std::array<double, 8192> ridge{};
    unsigned pos = 0;
    Glide gBody, gScrape, gRasp, gSqueal, gSkid, side, lag;
    double velocity = 0., last[4] = {0., 0., 0., 0.};
    const double bright = pole(9200.), deep = pole(1340.);

    void control(const Surface& s) {
        const double v = velocity = s.velocity, cr = s.packed;
        grain.rate(v * (2170. + 2350. * cr));
        chips.rate(v * (120. + 190. * cr + 130. * s.brake));
        snow.rate(v * (3560. + 3150. * s.slip));
        // Pressure lowers the board body; speed brightens the cut.
        const double k = std::max(.3, v) * (.99 + .13 * cr + .092 * last[0] + .041 * last[1]);
        under.retune(58. * k, .81);
        heel.retune(148. * k, 1.31);
        wood.retune((292. + 47. * s.force) * k, 1.93);
        edge1.retune(764. * k * (1. - .2 * s.brake), 1.42);
        edge2.retune(1780. * k, 1.52);
        edge3.retune(3940. * k, 1.27);
        tip.retune(std::min(12500., 8240. * k), .76);
        squeak.retune((1170. + 307. * last[2] + 132. * last[3]) * std::max(.4, v), 5.);
        gBody.target = s.force * std::pow(v, 1.39);
        gScrape.target = (.2 + .97 * s.slip) * (.6 + .69 * cr) * std::pow(v, 1.5);
        gRasp.target = s.force * (.48 + .53 * s.slip) * std::min(1., v * 1.6);
        gSqueal.target = .12 * cr * cr * s.slip * v;
        gSkid.target = s.brake * (.55 + .45 * s.brake) * std::pow(v, 1.2);
        side.target = .4 * s.turn;
        lag.target = bound(1.045 / std::max(6.5, s.speed) * kRate, 2., 8000.);
    }
    Stereo tick() {
        const double v = velocity;
        const double a = duvet.tick(r, v), b = groove.tick(r, v), d = rib.tick(r, v), e = texture.tick(r, v);
        const double u = score.tick(r, v), t = tooth.tick(r, v), w = kerf.tick(r, v), h = frost.tick(r, v);
        last[0] = u;
        last[1] = e;
        last[2] = u;
        last[3] = t;
        const double rough = bound(.87 + .38 * a + .39 * b + .34 * d + .18 * e, .12, 1.94);
        const double chatter = bound(1. + .43 * u + .36 * t + .29 * h + .25 * w, .19, 2.37);
        const double x = r.noise(), z = r.noise();

        // Nose, then tail, cross the same patch of snow 1.05 m apart.
        const double push = rough * (.67 * under(x) + .52 * heel(x) + .34 * wood(x)) * .8;
        ridge[pos & 8191u] = push;
        const double delay = lag.tick();
        const unsigned whole = unsigned(delay);
        const double rear = mix(ridge[(pos - whole) & 8191u], ridge[(pos - whole - 1u) & 8191u], delay - whole);
        ++pos;
        const double body = (push + .44 * rear + .24 * tail(z) * rough) * gBody.tick();

        const double strike = .43 * x + .33 * z + .32 * grain.tick(r) + .187 * chips.tick(r) + .18 * snow.tick(r);
        const double cut = .58 * edge1(strike) + .43 * edge2(strike) + .34 * edge3(strike) + .18 * tip(strike);
        const double scrape = (cut * gScrape.tick() + squeak(z) * gSqueal.tick()) * chatter;
        const double rasp = (.48 * base(z) + .26 * crumble(z)) * gRasp.tick() * (.57 + .53 * rough);

        const double p = side.tick();
        Stereo sum = foot.place(block.low(body, deep), .3 * p) * .098;
        sum += nose.place(water.low(scrape, bright), p + .1 * b) * .083;
        sum += trailing.place(rasp, -.55 * p + .09 * d) * .083;

        // Sideways braking: a broad plough that judders as the edge catches.
        const double skid = gSkid.tick();
        const double judder = bound(1. + .55 * u + .62 * d + .34 * t, .1, 2.3) * skid * .058;
        sum.l += judder * (.62 * ploughL(x) + .6 * shearL(x) + .36 * gritL(strike));
        sum.r += judder * (.62 * ploughR(z) + .6 * shearR(z) + .36 * gritR(strike));
        return sum;
    }
};

// Snow thrown off either side. It outlives edge contact by a moment.
struct Spray {
    struct Fan {
        Rng r;
        double direction;
        Drift mass{r, 6.81}, fray{r, 24.36}, dusting{r, 81.};
        Band pillow{206., .86}, pile{524., 1.08}, breakage{1630., 1.36}, mist{3840., 1.27}, dust{7380., 1.17};
        One flow;
        Ears ears;
        Glide amount;
        Fan(uint32_t seed, double d) : r(seed), direction(d) {}
    };
    Fan fans[2] = {Fan{0x4d81b6e3u, -1.}, Fan{0x1f3c9a57u, 1.}};
    Glide turn, firm;
    double velocity = 0.;
    const double rise = pole(17.), fall = pole(4.6);
    void control(const Surface& s, double lip) {
        velocity = s.velocity;
        turn.target = s.turn;
        firm.target = s.packed;
        for (Fan& f : fans)
            f.amount.target = (s.powder + lip) * std::pow(s.velocity, 1.4) * (.99 - .42 * s.turn * f.direction);
    }
    Stereo tick(double contact) {
        const double angle = turn.tick(), crust = firm.tick();
        Stereo sum;
        for (Fan& f : fans) {
            const double a = f.mass.tick(f.r, velocity), b = f.fray.tick(f.r, velocity),
                         u = f.dusting.tick(f.r, velocity);
            const double target = f.amount.tick() * contact;
            const double amp =
                f.flow.low(target, target > f.flow.y ? rise : fall) * std::max(.19, .89 + .31 * a + .28 * b + .18 * u);
            const double x = f.r.noise();
            const double lo = .49 * f.pillow(x) + .56 * f.pile(x);
            const double hi = .42 * f.breakage(x) + .25 * f.mist(x) + .14 * f.dust(x);
            const double y = (lo + hi * (.94 + .32 * u)) * (.86 - .21 * crust) * amp;
            sum += f.ears.place(y, f.direction * .62 + .15 * angle + .15 * a) * .06;
        }
        return sum;
    }
};

// A denser patch failing under the edge: shear builds, slips, builds again.
struct Clump {
    Rng r{0x5f7721u};
    Drift height{r, 21.2}, granules{r, 69.4}, stress{r, 137.};
    Band buckle{184., 2.4}, rib{446., 2.1}, split{1067., 2.5}, scrape{2730., 1.74}, frost{5960., 1.84};
    Resonator deck, teeth, crackle;
    Ears ears;
    double age = 0., span = 0., gain = 0., side = 0., v = 1.;
    double tension = 0., limit = 1., shed = 0., shards = 0., delayed = 0., scale = 1.;
    int tickCount = 0;
    bool active = false;
    void start(uint32_t seed, double duration, double amount, double where, double velocity) {
        r = Rng{seed};
        deck.set(r.range(225., 312.), .0052);
        teeth.set(r.range(560., 860.), .0031);
        crackle.set(r.range(1810., 2390.), .0018);
        for (Band* b : {&buckle, &rib, &split, &scrape, &frost})
            b->clear();
        age = 0.;
        span = duration;
        gain = amount;
        side = where;
        v = velocity;
        tension = shed = shards = delayed = 0.;
        limit = r.range(.4, .9);
        scale = r.range(.68, 1.18);
        tickCount = 0;
        active = true;
    }
    Stereo tick() {
        const double u = age / span;
        age += kDt;
        if (u >= 1.) {
            active = false;
            return {};
        }
        const double a = height.tick(r), b = granules.tick(r), d = stress.tick(r);
        const double edge = fade(u, 0., .29) * fade(u, 1., .57);
        const double grip = .48 + .52 * edge + .23 * a + .14 * b;
        tension += kDt * v * scale * (147. + 83. * grip + 57. * b);
        double impulse = 0.;
        if (tension >= limit) {
            const double energy = limit * r.range(.48, 1.63);
            impulse = energy * (r.next() < .62 ? 1. : -1.);
            shed += .86 * energy;
            shards += energy;
            tension -= limit;
            limit = r.range(.5, 1.36);
        }
        shed *= .984;
        shards *= .948;
        delayed += (shed - delayed) * .0063;
        if (tickCount++ % 24 == 0) {
            const double f = (.74 + .29 * grip + .14 * d) * v;
            rib.retune(438. * f, 2.);
            split.retune(1190. * f, 2.3);
            scrape.retune(2600. * f, 1.6);
        }
        const double x = r.noise(), y = r.noise();
        const double low = (.5 * buckle(x) + .52 * rib(y)) * delayed;
        const double hiss = (.6 * split(y) + .45 * scrape(x)) * shed + .33 * frost(x) * shards;
        const double knock = .36 * deck(impulse) + .4 * teeth(impulse) + .24 * crackle(impulse);
        return ears.place((low + hiss + knock) * (.86 + .21 * a + .29 * b) * gain * edge,
                          side + .12 * a - .27 * side * u);
    }
};

// ---------------------------------------------------------------- landing

struct Landing {
    // Sections of the base load the snow at slightly different moments.
    struct Patch {
        Rng r{0x81a33u};
        Drift grain{r, 78.}, snap{r, 29.}, lump{r, 12.4};
        Band base, belly, sinter, dry, sugar{1490., 1.46}, air{3710., 1.23};
        Ears ears;
        double delay = 0., span = .4, onset = .07, gain = 0., side = 0.;
    };
    // Compacted front, then the finer cloud opening around the rider.
    struct Lane {
        Rng r{0x20853u};
        Drift clod{r, 9.67}, spray{r, 46.}, grit{r, 121.};
        Band compact{174., 1.36}, clumps, sheet, powder, dust{5260., 1.13}, steam{8990., .77};
        Ears ears;
        double delay = 0., from = 0., to = 0., gain = 0.;
    };
    std::array<Patch, 4> patches;
    std::array<Lane, 3> lanes;
    double age = 0., length = 1., amount = 0., depth = 0., phase = 0.;
    int count = 0;
    bool active = false;

    void start(Rng& seed, double strength, double side) {
        amount = .14 + .92 * std::pow(strength, .85);
        depth = strength;
        length = .5 + .62 * strength;
        age = phase = 0.;
        count = 0;
        active = true;
        for (int i = 0; i < 4; ++i) {
            Patch& p = patches[size_t(i)];
            p.r = Rng{seed.bits()};
            p.delay = i * .018 * p.r.range(.71, 1.32);
            p.span = mix(.27, .465, strength) * p.r.range(.85, 1.17);
            p.onset = mix(.03, .058, strength) * p.r.range(.75, 1.22);
            p.gain = (i == 0 ? .68 : i == 1 ? .85 : i == 2 ? .62 : .51) * p.r.range(.82, 1.12);
            p.side = side + (i - 1.5) * .19;
            for (Band* b : {&p.base, &p.belly, &p.sinter, &p.dry, &p.sugar, &p.air})
                b->clear();
        }
        for (int i = 0; i < 3; ++i) {
            Lane& l = lanes[size_t(i)];
            l.r = Rng{seed.bits()};
            l.delay = i == 0 ? .02 : i == 1 ? .06 : .13;
            l.gain = i == 0 ? 1. : i == 1 ? .82 : .62;
            l.from = i == 0 ? side : i == 1 ? -.18 : .18;
            l.to = i == 0 ? -.2 * side : i == 1 ? -.86 : .86;
            for (Band* b : {&l.compact, &l.clumps, &l.sheet, &l.powder, &l.dust, &l.steam})
                b->clear();
        }
    }
    Stereo tick() {
        const bool tune = (count++ & 31) == 0;
        Stereo sum;
        // Weight arriving through the legs. One falling pressure pulse.
        phase += kTau * kDt * (45. + 31. * std::exp(-age / .045));
        const double press =
            std::sin(phase) * fade(age, 0., .014) * std::exp(-age / .078) * (.05 + .13 * depth) * amount;
        sum.l += press;
        sum.r += press;
        for (Patch& p : patches) {
            const double t = age - p.delay, q = t / p.span;
            if (t < 0. || q >= 1.)
                continue;
            const double a = p.lump.tick(p.r), b = p.snap.tick(p.r), d = p.grain.tick(p.r);
            if (tune) {
                const double f = 1.21 - .38 * fade(q, .04, .51) + .12 * b;
                p.base.retune(mix(80., 57., depth) * f, .91);
                p.belly.retune(132. * f, 1.2);
                p.sinter.retune(262. * f, 1.25);
                p.dry.retune(721. * f, 1.3);
            }
            const double load = fade(t, 0., p.onset) * fade(q, .98, .22);
            const double peel = fade(t, 0., p.onset * .56) * fade(q, .95, .11);
            const double x = p.r.noise(), y = p.r.noise();
            const double body = .84 * p.base(x) + .58 * p.belly(x) + .34 * p.sinter(y);
            const double edge = .39 * p.dry(y) + .24 * p.sugar(x) + .13 * p.air(y);
            const double shape =
                load * body * (.94 + .17 * a + .11 * b) + peel * edge * (1. + .49 * a + .38 * b + .22 * d);
            sum += p.ears.place(shape * p.gain * amount * .15, p.side);
        }
        bool sounding = age < .6;
        for (Lane& l : lanes) {
            const double u = (age - l.delay) / length;
            if (u < 1.)
                sounding = true;
            if (u < 0. || u >= 1.)
                continue;
            const double a = l.clod.tick(l.r), b = l.spray.tick(l.r), c = l.grit.tick(l.r);
            if (tune) {
                l.clumps.retune(392. * (1. + .28 * a + .37 * u), 1.2);
                l.sheet.retune(1481. * (1. + .27 * b - .32 * u), 1.1);
                l.powder.retune(2630. * (1. + .21 * a + .21 * b), 1.1);
            }
            const double x = l.r.noise();
            const double body = .58 * l.compact(x) + .47 * l.clumps(x) + .29 * l.sheet(x);
            const double airy = .36 * l.powder(x) + .275 * l.dust(x) + .127 * l.steam(x);
            const double wash =
                body * window(u, .126, .182, .126, .481) * .9 + airy * window(u, .157, .248, .15, .712) * .85;
            const double where = mix(l.from, l.to, fade(u, 0., .66)) + .14 * a;
            sum += l.ears.place(wash * l.gain * amount * .112 * (1. + .39 * a + .26 * b + .23 * c), where);
        }
        age += kDt;
        if (!sounding)
            active = false;
        return sum;
    }
};

// ------------------------------------------------------------ tree strike

struct Strike {
    Rng r{0x3b1d07u};
    Drift rustle{r, 29.}, tufts{r, 81.};
    std::array<Resonator, 7> trunk;
    Band bark{920., 1.1}, crack{2150., 1.}, snap{4700., .9}, chest{64., .9}, thud{128., 1.1};
    Band branch{1450., 1.1}, needles{3700., 1.}, twigs{6900., .9};
    Ears ears, foliage;
    double age = 0.;
    int n = 0, second = 1300;
    bool active = false;
    void start(uint32_t seed) {
        r = Rng{seed};
        const double hz[7] = {83., 134., 211., 343., 566., 1130., 1840.};
        const double life[7] = {.07, .062, .048, .032, .019, .009, .006};
        for (size_t i = 0; i < 7; ++i)
            trunk[i].set(hz[i] * r.range(.93, 1.07), life[i]);
        for (Band* b : {&bark, &crack, &snap, &chest, &thud, &branch, &needles, &twigs})
            b->clear();
        age = 0.;
        n = 0;
        second = int(r.range(.021, .034) * kRate);
        active = true;
    }
    Stereo tick() {
        const double q = n == 0 ? 1. : n == second ? -.52 : 0.;
        const double weight[7] = {.36, .5, .46, .36, .27, .17, .1};
        double wood = 0.;
        for (size_t i = 0; i < 7; ++i)
            wood += weight[i] * trunk[i](q);
        const double x = r.noise(), y = r.noise(), on = std::min(1., (n + 1) / 14.);
        const double split = (.62 * bark(x) * std::exp(-age / .021) + .55 * crack(x) * std::exp(-age / .0085) +
                              .3 * snap(x) * std::exp(-age / .0042)) *
                             on;
        const double mass = (.62 * chest(y) + .5 * thud(y)) * fade(age, 0., .009) * std::exp(-age / .085);
        Stereo sum = ears.place(.33 * wood + .23 * split + .17 * mass, .06);
        // Branches recoil; the shaken snow is added as grain clouds.
        const double a = rustle.tick(r), b = tufts.tick(r);
        const double shake = fade(age, .015, .09) * std::exp(-age / .21) * std::max(.05, .75 + .6 * a + .5 * b);
        sum += foliage.place((.48 * branch(y) + .34 * needles(y) + .16 * twigs(y)) * shake * .1, -.28 + .4 * a);
        age += kDt;
        ++n;
        if (age > 1.4)
            active = false;
        return sum;
    }
};

// ----------------------------------------------------- gates and the finish

// Air passing on both sides, with a faint consonance inside the breath.
struct Bloom {
    static constexpr int partials = 5;
    Rng r{0x16cab39u};
    std::array<Band, partials> left, right;
    std::array<double, partials> phaseL{}, phaseR{}, stepL{}, stepR{}, level{};
    Band passL{620., 1.}, passR{620., 1.}, silkL{2400., 1.}, silkR{2700., 1.};
    double age = 0., attack = .05, decay = .3, stagger = 0., whoosh = 0., centre = .07;
    int used = 3, count = 0;
    bool active = false;
    void start(uint32_t seed, double root, bool finish) {
        r = Rng{seed};
        const double ratio[partials] = {1., 1.5, 2., 3., 4.5};
        used = finish ? 5 : 3;
        attack = finish ? .24 : .035;
        decay = finish ? .95 : .24;
        stagger = finish ? .085 : .022;
        whoosh = finish ? .05 : .04;
        centre = finish ? .2 : .075;
        for (int k = 0; k < partials; ++k) {
            const size_t i = size_t(k);
            const double f = root * ratio[i];
            left[i].retune(f * .998, 22.);
            right[i].retune(f * 1.002, 22.);
            left[i].clear();
            right[i].clear();
            phaseL[i] = 0.;
            phaseR[i] = .4 * k;
            stepL[i] = kTau * kDt * f * .9992;
            stepR[i] = kTau * kDt * f * 1.0008;
            level[i] = (finish ? .021 : .019) / (1. + .55 * k);
        }
        for (Band* b : {&passL, &passR, &silkL, &silkR})
            b->clear();
        age = 0.;
        count = 0;
        active = true;
    }
    Stereo tick() {
        Stereo sum;
        const double x = r.noise(), y = r.noise();
        for (int k = 0; k < used; ++k) {
            const size_t i = size_t(k);
            const double t = age - stagger * k;
            if (t <= 0.)
                continue;
            const double e = level[i] * fade(t, 0., attack) * std::exp(-t / decay);
            phaseL[i] += stepL[i];
            phaseR[i] += stepR[i];
            if (phaseL[i] > kTau)
                phaseL[i] -= kTau;
            if (phaseR[i] > kTau)
                phaseR[i] -= kTau;
            const double tilt = (k & 1) ? .22 : -.22;
            sum.l += e * (1. - tilt) * (.72 * std::sin(phaseL[i]) + .85 * left[i](x));
            sum.r += e * (1. + tilt) * (.72 * std::sin(phaseR[i]) + .85 * right[i](y));
        }
        const double q = (age - centre) / centre;
        if (q < 6.) {
            if ((count & 31) == 0) {
                const double f = 1. - .24 * q / std::sqrt(1. + q * q);
                passL.retune(590. * f, 1.);
                passR.retune(640. * f, 1.);
                silkL.retune(2350. * f, .9);
                silkR.retune(2620. * f, .9);
            }
            const double e = whoosh * std::pow(1. + 2. * q * q, -1.1) * fade(age, 0., centre * .8) * fade(q, 6., 3.);
            const double wl = e * (.6 * passL(x) + .36 * silkL(x)), wr = e * (.6 * passR(y) + .36 * silkR(y));
            sum.l += wl + .12 * wr;
            sum.r += wr + .12 * wl;
        }
        age += kDt;
        ++count;
        if (age > decay * 7.5 + stagger * used)
            active = false;
        return sum;
    }
};

// Jacket and trousers on the rider ahead. Most useful when the board is quiet.
struct Cloth {
    Rng r{0x1076d33u};
    Drift drag{r, 5.2}, flap{r, 23.}, grain{r, 67.};
    Band sleeve{310., 1.2}, weave{980., 1.1}, nap{2450., 1.1};
    Ears ears;
    Glide amount;
    double velocity = 0.;
    Stereo tick() {
        const double a = drag.tick(r, velocity), b = flap.tick(r, velocity), c = grain.tick(r, velocity), x = r.noise();
        const double e = std::max(0., .25 + .55 * a + .75 * b + .4 * c);
        return ears.place((.5 * sleeve(x) + .5 * weave(x) + .3 * nap(x)) * e * amount.tick(), .1 * a);
    }
};

// Sparse feed-forward returns from the slope and trees. No reverb tail.
struct Space {
    static constexpr unsigned mask = 32767u;
    std::array<float, 32768> left{}, right{};
    unsigned pos = 0;
    One bankL, bankR, treeL, treeR, farL, farR;
    Glide close;
    const double gBank = pole(1570.), gTree = pole(2600.), gFar = pole(950.);
    static double tap(const std::array<float, 32768>& d, unsigned p, double secs) {
        return double(d[(p - unsigned(secs * kRate)) & mask]);
    }
    Stereo tick(Stereo x) {
        left[pos & mask] = float(x.l);
        right[pos & mask] = float(x.r);
        const unsigned p = pos++;
        const double near = close.tick();
        Stereo y;
        y.l = bankL.low(tap(right, p, .00671) + .51 * tap(left, p, .01114), gBank) * .17 * near;
        y.r = bankR.low(tap(left, p, .00591) + .47 * tap(right, p, .01271), gBank) * .17 * near;
        y.l += treeL.low(tap(left, p, .032) + .76 * tap(right, p, .0491) + .49 * tap(left, p, .118), gTree) * .075;
        y.r += treeR.low(tap(right, p, .037) + .72 * tap(left, p, .0563) + .51 * tap(right, p, .1361), gTree) * .075;
        y.l += farL.low(tap(left, p, .221) + .8 * tap(right, p, .437), gFar) * .06;
        y.r += farR.low(tap(right, p, .247) + .8 * tap(left, p, .561), gFar) * .06;
        return y;
    }
};

struct Master {
    Svf hpL, hpR;
    One warmL, warmR, sides, tiltL, tiltR;
    double power = 0., peak = 0.;
    const double gWarm = pole(13800.), gSide = pole(96.), gTilt = pole(1560.);
    const double attack = 1. - std::exp(-1. / (.0005 * kRate)), release = 1. - 1. / (.14 * kRate);
    Master() {
        hpL.tune(34., .72);
        hpR.tune(34., .72);
    }
    static double knee(double x) { // linear to 0.56, never beyond 0.84
        const double a = std::fabs(x);
        return a <= .56 ? x : std::copysign(.56 + .28 * std::tanh((a - .56) / .28), x);
    }
    Stereo tick(Stereo x) {
        const double mid = .5 * (x.l + x.r), side = sides.high(.5 * (x.l - x.r), gSide);
        double l = warmL.low(hpL.high(mid + side), gWarm), r = warmR.low(hpR.high(mid - side), gWarm);
        l += .11 * tiltL.high(l, gTilt);
        r += .11 * tiltR.high(r, gTilt);
        const double e = .5 * (l * l + r * r);
        power += (e - power) * (e > power ? .000537 : .000096);
        const double g = 1.12 * std::pow(1. + power / .02, -.25);
        l *= g;
        r *= g;
        const double top = std::max(std::fabs(l), std::fabs(r));
        if (top > peak)
            peak += (top - peak) * attack;
        else
            peak *= release;
        const double limit = peak > .56 ? .56 / peak : 1.;
        return {knee(l * limit), knee(r * limit)};
    }
};

// ---------------------------------------------------------- shared control

enum class Cue : uint8_t { landing, hit, gate, finish };
struct Message {
    Cue cue = Cue::gate;
    float amount = 0.f;
};

struct Controls {
    std::atomic<float> loose{0.f}, ice{0.f}, speed{0.f}, turn{0.f}, brake{0.f}, height{0.f};
    std::atomic<bool> airborne{false}, muted{false}, closing{false}, silent{false};
    std::atomic<int> mode{0};
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<bool>::is_always_lock_free,
                  "lock-free atomics required");

    static constexpr uint32_t capacity = 64;
    std::array<Message, capacity> ring{};
    std::atomic<uint32_t> written{0}, consumed{0};
    void push(Cue cue, float amount) {
        const uint32_t w = written.load(std::memory_order_relaxed);
        if (w - consumed.load(std::memory_order_acquire) >= capacity)
            return;
        ring[w % capacity] = Message{cue, amount};
        written.store(w + 1, std::memory_order_release);
    }
    bool pop(Message& m) {
        const uint32_t c = consumed.load(std::memory_order_relaxed);
        if (c == written.load(std::memory_order_acquire))
            return false;
        m = ring[c % capacity];
        consumed.store(c + 1, std::memory_order_release);
        return true;
    }
    // Only while no renderer is running.
    void discard() { consumed.store(written.load(std::memory_order_relaxed), std::memory_order_relaxed); }
};

class Engine {
  public:
    Controls controls;

    void render(float* left, float* right, int stride, int frames) {
        for (int i = 0; i < frames; ++i) {
            if (clock == 0)
                control();
            if (++clock == kBlock)
                clock = 0;
            const Stereo y = sample();
            left[i * stride] = std::isfinite(y.l) ? float(y.l) : 0.f;
            right[i * stride] = std::isfinite(y.r) ? float(y.r) : 0.f;
        }
        controls.silent.store(output <= 0., std::memory_order_release);
    }

  private:
    Rng r{0xec5ab7f2u};
    Wind wind;
    Board board;
    Spray spray;
    Cloth cloth;
    Grains grains;
    std::array<Cloud, 12> clouds{};
    std::array<Clump, 4> clumps{};
    std::array<Landing, 3> landings{};
    std::array<Strike, 2> strikes{};
    std::array<Bloom, 4> blooms{};
    Space space;
    Master master;
    Surface surface;
    Drift patch{r, .33};

    int clock = 0, gateIndex = 0;
    double loose = 0., ice = 0., speedA = 0., speedB = 0., turn = 0., brake = 0., heightA = 0., heightB = 0.;
    double torqueSlow = 0., aloft = 0., impact = 0., stun = 0., lip = 0., groundTime = 0.;
    double airBus = 0., contactBus = 0., eventBus = 0.;
    bool wasAirborne = false, grounded = true, outputOn = true;
    double contact = 0., output = 0., wake = 0.;
    Glide airGain, contactGain, eventGain, muffle;
    One softL, softR;
    const double contactRise = 1. - std::exp(-kDt / .042), contactFall = 1. - std::exp(-kDt / .006);
    const double gSoft = pole(1250.);

    template <class T, size_t N> static T& voice(std::array<T, N>& pool) {
        T* oldest = &pool[0];
        for (T& v : pool) {
            if (!v.active)
                return v;
            if (v.age > oldest->age)
                oldest = &v;
        }
        return *oldest;
    }
    void cloud(double wait, double span, double number, double strength, double lo, double hi, double from, double to,
               double spread, double hard) {
        Cloud& c = voice(clouds);
        c.wait = wait;
        c.age = 0.;
        c.span = span;
        c.density = 2.1 * number / span;
        c.strength = strength;
        c.lo = lo;
        c.hi = hi;
        c.from = from;
        c.to = to;
        c.spread = spread;
        c.hard = hard;
        c.active = true;
    }
    static int after(double secs) { return int(secs * kRate); }

    void land(double s) {
        const double side = .22 * turn;
        voice(landings).start(r, s, side);
        impact = std::max(impact, s);
        const double g = .2 + .8 * s;
        // Dense settling, then a wider and finer fall of powder.
        cloud(0., .2 + .08 * s, 40. + 95. * s, .05 * g, 261., 1430., side - .2, side + .2, .34, .38);
        cloud(.05, .34 + .36 * s, 60. + 270. * s, .15 * g, 834., 10700., .2, -.2, .9, .75);
        if (s > .25)
            cloud(.17, .45 + .45 * s, 95. * s, .1 * g, 1700., 11800., -.3, .42, .68, .85);
        // Bindings and boots catch up as the knees fold.
        grains.add(.05 * g, .16, 122., .024, .2, after(.012));
        grains.add(.06 * g, .2, 183., .02, .42, after(.052));
        grains.add(.045 * g, -.13, 364., .011, .5, after(.071));
        grains.add(.045 * g, -.24, 228., .026, .6, after(.127));
    }
    void takeoff() {
        const double g = bound(surface.velocity, .2, 1.4);
        lip = .55;
        grains.add(.06 * g, .07, 223., .017, .45);
        grains.add(.04 * g, -.12, 417., .012, .6, after(.021));
        cloud(0., .24, 34., .055 * g, 420., 5200., -.1, .1, .45, .65);
        cloud(.05, .38, 40., .045 * g, 1500., 11000., .1, -.1, .75, .8);
    }
    void strike() {
        voice(strikes).start(r.bits());
        voice(landings).start(r, .42, .05);
        stun = 1.;
        cloud(.012, .16, 34., .11, 480., 3900., .05, .2, .4, .95);
        cloud(.2, 1.15, 210., .085, 700., 9200., -.25, .3, .85, .6);
        cloud(.28, .8, 16., .1, 130., 420., -.2, .25, .55, .15);
    }
    void clump(const Surface& s) {
        const double torque = std::fabs(s.turn);
        const double g = r.range(.5, 1.25) * (.4 + .6 * torque + .35 * s.brake) * std::min(1.2, s.velocity);
        const double side = .45 * s.turn + .2 * r.bipolar();
        voice(clumps).start(r.bits(), r.range(.11, .27), .085 * g, side, bound(s.velocity, .45, 1.5));
        const int pieces = 1 + int(3.4 * r.next());
        for (int i = 0; i < pieces; ++i)
            grains.add(.075 * g * r.range(.35, 1.), -.5 * s.turn + .4 * r.bipolar(), r.logrange(190., 760.),
                       r.range(.006, .013), .3, after(r.range(.05, .3)));
    }

    void receive(const Message& m) {
        static constexpr double roots[5] = {293.665, 329.628, 369.994, 329.628, 440.};
        switch (m.cue) {
        case Cue::landing:
            land(bound(double(m.amount), 0., 1.));
            break;
        case Cue::hit:
            strike();
            break;
        case Cue::gate:
            voice(blooms).start(r.bits(), roots[gateIndex], false);
            gateIndex = (gateIndex + 1) % 5;
            break;
        case Cue::finish:
            voice(blooms).start(r.bits(), 146.832, true);
            cloud(.12, 1.3, 90., .035, 2600., 11500., -.2, .2, .95, .7);
            gateIndex = 0;
            break;
        }
    }

    void control() {
        const auto relaxed = std::memory_order_relaxed;
        // Drain first: the acquire makes the matching frame state visible.
        Message m;
        std::array<Message, 8> inbox;
        size_t received = 0;
        while (received < inbox.size() && controls.pop(m))
            inbox[received++] = m;

        const int mode = controls.mode.load(relaxed);
        const bool riding = mode == 1, paused = mode == 2, results = mode == 3;
        const bool airborne = controls.airborne.load(relaxed) && (riding || paused || results);
        outputOn = !controls.muted.load(relaxed) && !controls.closing.load(relaxed);

        const double wanted = riding || paused ? double(controls.speed.load(relaxed)) : results ? 7. : 6.;
        const double follow = lag(riding || paused ? .055 : .6);
        speedA += (wanted - speedA) * follow;
        speedB += (speedA - speedB) * follow;
        turn += (double(controls.turn.load(relaxed)) - turn) * lag(.038);
        brake += (double(controls.brake.load(relaxed)) - brake) * lag(.055);
        const double h = airborne ? double(controls.height.load(relaxed)) : 0.;
        heightA += (h - heightA) * lag(.05);
        heightB += (heightA - heightB) * lag(.08);
        aloft += ((airborne ? 1. : 0.) - aloft) * lag(airborne ? .07 : .11);

        const double raw = std::max(0., speedB) / 15.;
        const double v = raw * 1.22 / (1. + .22 * raw); // gentle top-end compression
        const double open = aloft * (.28 + .72 * (1. - std::exp(-std::max(0., heightB) / 3.6)));
        const double falling = aloft * bound((heightB - heightA) / (.08 * 9.), 0., 1.);
        impact *= std::exp(-kStep / .24);
        stun *= std::exp(-kStep / .48);
        lip *= std::exp(-kStep / .1);

        const double torque = std::fabs(turn);
        torqueSlow += (torque - torqueSlow) * lag(.17);
        const double bite = bound(1.5 * (torque - torqueSlow), 0., 1.);
        Surface& s = surface;
        const double wander = patch.tick(r, v * kBlock); // crust and powder patches
        s.velocity = v;
        s.speed = speedB;
        s.turn = turn;
        s.brake = brake;
        // Cross the same drifts as the board. Keep granular variation within each material.
        loose += (controls.loose.load(relaxed) - loose) * lag(.065);
        ice += (controls.ice.load(relaxed) - ice) * lag(.055);
        s.packed = bound(.4 + .4 * wander * (1. - .65 * loose) + .54 * ice - .34 * loose, .03, .97);
        s.force = .37 + .71 * torque + .36 * brake + .57 * impact + .32 * bite;
        s.slip = .07 + .92 * std::pow(torque, 1.46) + .41 * impact + .42 * brake + .34 * bite;
        s.powder = .15 + .88 * torque + .85 * impact + .85 * brake + .65 * bite;

        s.powder *= (1. + .32 * loose - .58 * ice);
        s.slip *= (1. + .30 * ice - .22 * loose);
        grounded = !airborne;
        if (airborne && !wasAirborne && groundTime > .12 && riding)
            takeoff();
        groundTime = airborne ? 0. : groundTime + kStep;
        wasAirborne = airborne;
        for (size_t i = 0; i < received; ++i)
            receive(inbox[i]);

        // Irregular contact details, only while the board is on the snow.
        if (riding && grounded && v > .12) {
            const double busy = std::min(1.4, v);
            if (r.next() < kStep * busy * (.22 + 1.75 * torque + 1.1 * brake + .8 * s.packed * torque))
                clump(s);
            if (r.next() < kStep * busy * (9. + 34. * torque * torque + 9. * s.packed + 30. * brake))
                grains.add(r.range(.014, .07) * busy, .42 * turn + .5 * r.bipolar(), r.logrange(834., 8310.),
                           r.logrange(.00042, .0035), .72, int(r.next() * kBlock));
        }
        for (Cloud& c : clouds)
            c.tick(grains);

        wind.control(v, open, falling, turn, brake);
        board.control(s);
        spray.control(s, lip);
        cloth.velocity = v;
        cloth.amount.target = .02 * std::min(1.6, v * v) * (.55 + .75 * aloft);
        space.close.target = 1. - .85 * open;

        const double airTo = riding ? 1. : paused ? .1 : results ? 1.2 : 1.35;
        airBus += (airTo - airBus) * lag(paused ? .04 : riding ? .16 : .5);
        contactBus += ((riding ? 1. : 0.) - contactBus) * lag(paused ? .03 : riding ? .09 : results ? .42 : .15);
        eventBus += ((riding || results ? 1. : 0.) - eventBus) * lag(paused ? .03 : riding ? .05 : .2);
        airGain.target = airBus * (1. - .2 * impact) * (1. - .55 * stun);
        contactGain.target = contactBus * (1. - .8 * stun);
        eventGain.target = eventBus;
        muffle.target = .6 * stun;
    }

    Stereo sample() {
        contact += ((grounded ? 1. : 0.) - contact) * (grounded ? contactRise : contactFall);
        const double cg = contactGain.tick();

        Stereo touch = board.tick();
        for (Clump& c : clumps)
            if (c.active)
                touch += c.tick();
        Stereo ride = (touch * contact + spray.tick(contact) + cloth.tick()) * cg;

        Stereo events = grains.tick();
        for (Landing& l : landings)
            if (l.active)
                events += l.tick();
        for (Strike& k : strikes)
            if (k.active)
                events += k.tick();
        const double eg = eventGain.tick();
        events = events * eg;

        Stereo bed = wind.tick() * airGain.tick() + ride;
        // The strike briefly closes down the surrounding sound.
        const double dull = muffle.tick();
        bed.l = mix(bed.l, softL.low(bed.l, gSoft), dull);
        bed.r = mix(bed.r, softR.low(bed.r, gSoft), dull);

        Stereo mixdown = bed + events + space.tick(ride + events);
        Stereo tone;
        for (Bloom& b : blooms)
            if (b.active)
                tone += b.tick();
        mixdown += tone * eg;

        // Linear ramps reach exact digital silence in 20 ms.
        output = bound(output + (outputOn ? 1. : -1.) / (.02 * kRate), 0., 1.);
        wake = std::min(1., wake + 1. / (.45 * kRate));
        return master.tick(mixdown) * (ease(output) * ease(wake));
    }
};

} // namespace snowaudio_detail

class SnowAudio {
  public:
    SnowAudio() : engine_(std::make_unique<snowaudio_detail::Engine>()) {}
    ~SnowAudio() { stop(); }
    SnowAudio(const SnowAudio&) = delete;
    SnowAudio& operator=(const SnowAudio&) = delete;

    void start() {
        wanted_ = true;
        if (!unit_)
            open();
    }

    void stop() {
        wanted_ = false;
        if (!unit_)
            return;
        auto& c = engine_->controls;
        c.silent.store(false, std::memory_order_release);
        c.closing.store(true, std::memory_order_release);
        // Allow the short fade to finish, but never wait on a dead device.
        for (int i = 0; i < 40 && !c.silent.load(std::memory_order_acquire); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        AudioOutputUnitStop(unit_);
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
        unit_ = nullptr;
        c.closing.store(false, std::memory_order_release);
    }

    void snow(float loose, float ice) {
        engine_->controls.loose.store(clean(loose, 0.f, 1.f), std::memory_order_relaxed);
        engine_->controls.ice.store(clean(ice, 0.f, 1.f), std::memory_order_relaxed);
    }
    void update(float speedMps, float turn, float braking, bool airborne, float heightAboveGroundM, float landing,
                bool hit, bool gate, bool finish, int mode, bool muted) {
        using snowaudio_detail::Cue;
        auto& c = engine_->controls;
        const auto relaxed = std::memory_order_relaxed;
        c.speed.store(clean(speedMps, 0.f, 60.f), relaxed);
        c.turn.store(clean(turn, -1.f, 1.f), relaxed);
        c.brake.store(clean(braking, 0.f, 1.f), relaxed);
        c.height.store(clean(heightAboveGroundM, 0.f, 200.f), relaxed);
        c.airborne.store(airborne, relaxed);
        c.mode.store(mode, relaxed);
        c.muted.store(muted, relaxed);

        // Queued, so that no pulse can fall between two audio callbacks.
        const float impact = clean(landing, 0.f, 1.f);
        if (mode == 1 || mode == 3) {
            if (impact > 0.f && !lastLanding_)
                c.push(Cue::landing, impact);
            if (hit && !lastHit_)
                c.push(Cue::hit, 1.f);
            if (finish && !lastFinish_)
                c.push(Cue::finish, 1.f);
            else if (gate && !lastGate_)
                c.push(Cue::gate, 1.f);
        }
        lastLanding_ = impact > 0.f;
        lastHit_ = hit;
        lastGate_ = gate;
        lastFinish_ = finish;

        // Launched without an output device: look again occasionally.
        if (wanted_ && !unit_ && std::chrono::steady_clock::now() >= retry_)
            open();
    }

    // For a separate instance that has not been started. 48 kHz stereo.
    void renderOffline(float* interleavedStereo, int frames) {
        if (!interleavedStereo || frames <= 0)
            return;
        if (unit_) {
            std::fill_n(interleavedStereo, size_t(frames) * 2, 0.f);
            return;
        }
        engine_->render(interleavedStereo, interleavedStereo + 1, 2, frames);
    }

  private:
    std::unique_ptr<snowaudio_detail::Engine> engine_;
    AudioUnit unit_ = nullptr;
    bool wanted_ = false;
    bool lastLanding_ = false, lastHit_ = false, lastGate_ = false, lastFinish_ = false;
    std::chrono::steady_clock::time_point retry_{};

    static float clean(float x, float lo, float hi) {
        return std::isfinite(x) ? std::min(hi, std::max(lo, x)) : (lo > 0.f ? lo : 0.f);
    }

    static OSStatus callback(void* context, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames,
                             AudioBufferList* data) {
        if (!data)
            return noErr;
        auto* engine = static_cast<snowaudio_detail::Engine*>(context);
        if (data->mNumberBuffers >= 2 && data->mBuffers[0].mData && data->mBuffers[1].mData) {
            engine->render(static_cast<float*>(data->mBuffers[0].mData), static_cast<float*>(data->mBuffers[1].mData),
                           1, int(frames));
        } else {
            for (UInt32 b = 0; b < data->mNumberBuffers; ++b)
                if (data->mBuffers[b].mData)
                    std::fill_n(static_cast<char*>(data->mBuffers[b].mData), data->mBuffers[b].mDataByteSize, char(0));
        }
        return noErr;
    }

    // The default-output unit has no input side, follows changes of the
    // system output device and converts from 48 kHz where necessary.
    void open() {
        retry_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        AudioComponentDescription wanted{};
        wanted.componentType = kAudioUnitType_Output;
#if TARGET_OS_IPHONE
        wanted.componentSubType = kAudioUnitSubType_RemoteIO;
#else
        wanted.componentSubType = kAudioUnitSubType_DefaultOutput;
#endif
        wanted.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &wanted);
        AudioUnit unit = nullptr;
        if (!component || AudioComponentInstanceNew(component, &unit) != noErr || !unit)
            return;

#if !TARGET_OS_IPHONE
        AudioDeviceID device = 0;
        UInt32 size = sizeof(device);
        const OSStatus query = AudioUnitGetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                                    kAudioUnitScope_Global, 0, &device, &size);
        if (query == noErr && device == 0) {
            AudioComponentInstanceDispose(unit);
            return;
        }
#endif

        AudioStreamBasicDescription format{};
        format.mSampleRate = snowaudio_detail::kRate;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags =
            AudioFormatFlags(kAudioFormatFlagsNativeFloatPacked) | AudioFormatFlags(kAudioFormatFlagIsNonInterleaved);
        format.mBytesPerPacket = sizeof(float);
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = sizeof(float);
        format.mChannelsPerFrame = 2;
        format.mBitsPerChannel = 32;
        AURenderCallbackStruct render{};
        render.inputProc = &SnowAudio::callback;
        render.inputProcRefCon = engine_.get();

        // Nothing is rendering yet, so old pulses can be dropped safely.
        engine_->controls.discard();
        engine_->controls.closing.store(false, std::memory_order_release);

        OSStatus status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format,
                                               sizeof(format));
        if (status == noErr)
            status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &render,
                                          sizeof(render));
        if (status == noErr)
            status = AudioUnitInitialize(unit);
        if (status == noErr) {
            status = AudioOutputUnitStart(unit);
            if (status != noErr)
                AudioUnitUninitialize(unit);
        }
        if (status != noErr) {
            AudioComponentInstanceDispose(unit);
            return;
        }
        unit_ = unit;
    }
};
