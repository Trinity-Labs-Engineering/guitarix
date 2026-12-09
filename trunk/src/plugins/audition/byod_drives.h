// Adaptations of Jatin Chowdhury's BYOD processors, GPL-3.0.
// See SOURCES.md for pinned upstream sources and modifications.
#pragma once
#include "common.h"
#include "vendor/chowdsp_wdf/chowdsp_wdf.h"

namespace audition {
namespace wdft = chowdsp::wdft;
struct OmegaProvider {
    template<class T> static T omega(T x) {
        // Solve w+log(w)=x. Avoid overflow in exp(x) for large port waves.
        T w = x > T(1) ? x-std::log(x) : std::exp(x);
        w = std::max(w, T(1e-30));
        for (int i=0; i<4; ++i) {
            T f = w+std::log(w)-x;
            w = std::max(T(1e-30), w - f*w/(w+1));
        }
        return w;
    }
};
#include "vendor/byod/MouseDriveWDF.h"
#include "vendor/byod/ZenDriveWDF.h"
#include "vendor/byod/KingOfToneOverdrive.h"
#include "vendor/byod/KingOfToneClipper.h"
#include "vendor/byod/FlapjackWDF.h"

class Mouse {
    MouseDriveWDF wdf;
    RateBridge bridge;
    OnePole tone, dc;
    double fs=96000, level=1, lastDrive=-1;
public:
    void configure(const Params& p) {
        if (p[0]!=lastDrive) {
            wdf.Rd_C4.setResistanceValue(std::max(1.0, 100000*logPot(p[0])));
            lastDrive=p[0];
        }
        // RAT Filter: 1k + 100k rheostat feeding 3.3 nF; clockwise is darker.
        tone.lowpass(1/(2*pi*(1000+100000*p[1])*3.3e-9),fs);
        level=db(p[2]);
    }
    void prepare(double rate,const Params& p) {
        fs=2*rate; bridge.prepare(rate,fs); lastDrive=-1;
        wdf.prepare(fs); configure(p); dc.highpass(20,fs);
        reset();
    }
    void reset() {
        wdf.reset(std::max(1.0, 100000*logPot(lastDrive)));
        bridge.reset(); tone.reset(); dc.reset();
    }
    double raw(double x) { return dc.tick(tone.tick(wdf.process(x))); }
    double tick(double x) { return level*bridge.tick(x,[this](double v){return raw(v);}); }
};

class Yen {
    ZenDriveWDF wdf;
    RateBridge bridge;
    OnePole tone, dc;
    double fs=96000, level=1, offset=0, lastGain=-1, lastVoice=-1;
public:
    void configure(const Params& p) {
        if(p[0]!=lastGain || p[1]!=lastVoice) {
            wdf.setParameters(1-p[1],logPot(p[0])); lastGain=p[0]; lastVoice=p[1];
        }
        tone.lowpass(600*std::pow(20.0,p[2]),fs); level=db(p[3]);
    }
    void prepare(double rate,const Params& p) {
        fs=rate*2; bridge.prepare(rate,fs); lastGain=lastVoice=-1;
        wdf.prepare(fs); configure(p); dc.highpass(20,fs);
        reset();
    }
    void reset() {
        offset=wdf.reset(ZenDriveWDF::R9*std::max(logPot(lastGain),0.001));
        bridge.reset(); tone.reset(); dc.reset();
    }
    double tick(double x) {
        return level*bridge.tick(x,[this](double v){return tone.tick(dc.tick((wdf.processSample(v*0.5)-offset)*db(-10)));});
    }
};

class ToneKing {
    KingOfToneOverdrive od;
    std::array<double,8> initialWaves{};
    decltype(od.dp.wdf) initialDiode{};
    KingOfToneClipper clip;
    decltype(od.R9_C7_Vin) initial{10000,0.1e-6};
    RateBridge bridge;
    OnePole input,tone;
    Filter<3> gain;
    Filter<1> bypass;
    std::array<OnePole,3> dc;
    double fs=96000, level=1, lastDrive=-1, initialOutput=0;
    std::array<double,3> mix{0,1,0};
    int mode=1;
public:
    void configure(const Params& p) {
        if(lastDrive!=p[0]) {
            // BYOD's complete third-order drive-amplifier transfer function.
            double rd=10000+100000*std::pow(p[0],1.5);
            double r1b2=1e-8*1e-8*33000*27000, r1b1=1e-8*(33000+27000);
            double r1a2=1e-8*1e-8*(33000+27000), r1a0=2e-8;
            double r2a1=100e-12*rd;
            std::array<double,4> a{r1b2*r2a1,r1b1*r2a1+r1b2,r2a1+r1b1,1};
            auto b=a; b[1]+=r1a2*rd; b[3]+=r1a0*rd;
            gain.analog(b,a,2*pi*4000/std::tan(pi*4000/fs)); lastDrive=p[0];
        }
        tone.lowpass(700*std::pow(18.0,p[1]),fs); level=db(p[2]); mode=int(p[3]);
    }
    double raw(double x) {
        double v=gain.tick(input.tick(x*0.2));
        double over=v; od.processBlock(&over,1);
        double direct=bypass.tick(v)*db(-30)+4.5;
        double both=std::clamp(over,3.0,6.0), hard=std::clamp(direct,3.0,6.0);
        clip.processBlock(&hard,1); clip.processBlock(&both,1);
        double modes[3]={dc[0].tick(hard*db(45)), dc[1].tick(over*db(-12)), dc[2].tick(both*db(27))};
        double y=0;
        for(int i=0;i<3;++i) {mix[i]+=(double(i==mode)-mix[i])*(1-std::exp(-1/(0.01*fs))); y+=mix[i]*modes[i];}
        return tone.tick(y);
    }
    void prepare(double rate,const Params& p) {
        fs=rate*2; bridge.prepare(rate,fs); lastDrive=-1;
        input.highpass(1/(2*pi*1e-8*1e6),fs);
        bypass.analog({0.1e-6*(10000+220000),1},{0.1e-6*10000,1},2*fs);
        for(auto& f:dc)f.highpass(20,fs);
        od.prepare(fs); configure(p);
        for(int i=0;i<20000;++i)raw(0);
        initialOutput=0;od.processBlock(&initialOutput,1);
        initial=od.R9_C7_Vin;initialWaves=od.R.saveWaves();initialDiode=od.dp.wdf;reset();
    }
    void reset() {
        od.R9_C7_Vin=initial;od.R.restoreWaves(initialWaves);od.dp.wdf=initialDiode;bridge.reset(); input.reset(); gain.reset(); bypass.reset(); tone.reset();
        // DC is removed analytically at each branch on reset, preventing a bias step.
        for(auto& f:dc)f.reset();
        lastDrive=-1; mix={0,0,0}; mix[mode]=1;
        for(int i=0;i<3;++i) {
            // The finite-gain overdrive's bias is not exactly 4.5 V. Both
            // branches fed by it must start with its saved operating point.
            double zero=i==1?initialOutput*db(-12):0;
            if(i!=1) {zero=i==0?4.5:std::clamp(initialOutput,3.0,6.0);clip.processBlock(&zero,1);zero*=db(i==0?45:27);}
            dc[i].z[0]=-dc[i].b[0]*zero;
        }
    }
    double tick(double x) {return level*bridge.tick(x,[this](double v){return raw(v);});}
};

class Flapjack {
    FlapjackWDF wdf;
    using Caps = decltype(std::make_tuple(wdf.Vin_C1,wdf.C2,wdf.C6,wdf.C7,wdf.C8_C9));
    struct Bias {
        Caps caps;
        std::array<double,20> waves;
        double offset;
    };
    Bias initial[3];
    RateBridge bridge;
    OnePole dc;
    ModeTransition mode;
    Params controls{}, last{};
    double level=1;

    void applyControls() {
        if (controls[0]!=last[0] || controls[1]!=last[1] || controls[2]!=last[2] || mode.current!=last[4]) {
            const double drive=controls[0]*(mode.current==2 ? 0.9 : 1);
            wdf.setParams((1-drive)*(1-drive),std::clamp(controls[1],0.001,0.999),controls[2]);
            last=controls;
            last[4]=mode.current;
        }
        level=-db(-12+(mode.current==0 ? 3 : mode.current==1 ? 4.5 : 5.5))*db(controls[3]);
    }
    double circuit(double x) {
        if(mode.current==0)return wdf.processSample<FlapjackClipMode::HardClip>(x);
        if(mode.current==1)return wdf.processSample<FlapjackClipMode::AlgSigmoid>(x);
        return wdf.processSample<FlapjackClipMode::LightFold>(x);
    }
    void restore(int index) {
        const Bias& bias=initial[index];
        std::tie(wdf.Vin_C1,wdf.C2,wdf.C6,wdf.C7,wdf.C8_C9)=bias.caps;
        last.fill(-1);
        applyControls();
        wdf.R.restoreWaves(bias.waves);
        bridge.reset();
        dc.reset();
    }
public:
    Flapjack() : initial{{caps(),{},0}, {caps(),{},0}, {caps(),{},0}} {}
    Caps caps() const { return {wdf.Vin_C1,wdf.C2,wdf.C6,wdf.C7,wdf.C8_C9}; }
    void configure(const Params& p) {
        controls=p;
        mode.target=int(p[4]);
        applyControls();
    }
    void prepare(double rate,const Params& p) {
        const double fs=2*rate;
        bridge.prepare(rate,fs);
        dc.highpass(20,fs);
        controls=p;
        mode.prepare(rate);
        for (int i=0;i<3;++i) {
            mode.reset(i);
            wdf.prepare(fs);
            last.fill(-1);
            applyControls();
            double offset=0;
            for(int j=0;j<20000;++j)offset=circuit(0);
            initial[i]={caps(),wdf.R.saveWaves(),offset};
        }
        mode.target=int(p[4]);
        reset();
    }
    void reset() { mode.reset(mode.target); restore(mode.current); }
    double tick(double x) {
        mode.advance([this](int next){restore(next);});
        return mode.gain*level*bridge.tick(x,[this](double v){return dc.tick(circuit(v)-initial[mode.current].offset);});
    }
};
} // namespace audition
