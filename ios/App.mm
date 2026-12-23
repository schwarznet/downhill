// DOWNHILL for iPhone - UIKit scene, touch controls, HUD and menus around the shared game and renderer.
// Nothing here asks which device or orientation it is on. Every layout follows the root view's own bounds,
// safe area and reserved regions, so folding, rotating and window resizing all take the same path.
#import <UIKit/UIKit.h>
#import <MetalKit/MetalKit.h>
#import <AVFoundation/AVFoundation.h>
#include "../src/ControllerHaptics.h"
#include "../src/Movie.h"
#include "../src/SnowAudio.h" // Include before the abbreviated macros in Shared.metal.
#include "../src/Game.h"

static NSString *const kScore = @"bestScore", *const kTime = @"bestTime", *const kMute = @"muted",
                       *const kSkipRumble = @"skipVibration", *const kRidden = @"hasRidden";

static UIColor* tone(Col c, CGFloat a = 1) {
    return [UIColor colorWithRed:c.r green:c.g blue:c.b alpha:a];
}
static UIFont* face(CGFloat size, bool strong = true) {
    return [UIFont fontWithName:strong ? @"AvenirNext-DemiBold" : @"AvenirNext-Medium" size:size]
               ?: [UIFont systemFontOfSize:size weight:strong ? UIFontWeightSemibold : UIFontWeightMedium];
}
// Menu type follows the reader's text size. The HUD stays fixed so it cannot cover the run.
static UIFont* menuFace(CGFloat size, bool strong = true) {
    return [UIFontMetrics.defaultMetrics scaledFontForFont:face(size, strong) maximumPointSize:size * 1.6];
}
static NSString* str(const std::string& s) {
    return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}
static UILabel* label(UIFont* font, UIColor* color, NSTextAlignment align = NSTextAlignmentLeft) {
    UILabel* l = [UILabel new];
    l.font = font;
    l.textColor = color;
    l.textAlignment = align;
    l.shadowColor = tone(INK, .55);
    l.shadowOffset = CGSizeMake(0, 1);
    return l;
}
static void setText(UILabel* l, NSString* t) {
    if (![l.text isEqualToString:t])
        l.text = t;
}

// ================================================================ touch controls
// A floating stick. It centres wherever the thumb lands: sideways carves or spins, up tucks, down brakes.
@interface StickView : UIView
@property(nonatomic, readonly) float steer, tuck, brake;
- (void)letGo;
@end
@implementation StickView {
    UIView *_ring, *_knob;
    UITouch* _touch;
    CGPoint _origin;
}
static const CGFloat kReach = 46;
- (instancetype)initWithFrame:(CGRect)f {
    if ((self = [super initWithFrame:f])) {
        _ring = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 128, 128)];
        _ring.layer.cornerRadius = 64;
        _ring.layer.borderWidth = 1.5;
        _ring.layer.borderColor = tone(WHITE, .55).CGColor;
        _ring.backgroundColor = tone(INK, .28);
        _ring.userInteractionEnabled = NO;
        _knob = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 58, 58)];
        _knob.layer.cornerRadius = 29;
        _knob.backgroundColor = tone(WHITE, .82);
        _knob.userInteractionEnabled = NO;
        [self addSubview:_ring];
        [self addSubview:_knob];
        NSArray* marks = @[ @"chevron.left", @"chevron.right", @"chevron.up", @"chevron.down" ];
        const CGPoint at[] = {{14, 64}, {114, 64}, {64, 14}, {64, 114}};
        for (int i = 0; i < 4; i++) {
            UIImageView* m = [[UIImageView alloc]
                initWithImage:[UIImage systemImageNamed:marks[i]
                                      withConfiguration:[UIImageSymbolConfiguration
                                                            configurationWithPointSize:11
                                                                                weight:UIImageSymbolWeightBold]]];
            m.tintColor = tone(WHITE, .8);
            [m sizeToFit];
            m.center = at[i];
            [_ring addSubview:m];
        }
        self.isAccessibilityElement = YES;
        self.accessibilityLabel = @"Steering";
        self.accessibilityHint = @"Drag sideways to carve or spin, up to tuck, down to brake.";
        self.accessibilityTraits = UIAccessibilityTraitAllowsDirectInteraction;
    }
    return self;
}
- (CGPoint)rest {
    const CGSize s = self.bounds.size;
    return CGPointMake(std::min<CGFloat>(84, s.width / 2), s.height - std::min<CGFloat>(80, s.height / 2));
}
- (void)place:(CGPoint)knob {
    _ring.center = _origin;
    _knob.center = knob;
    _ring.alpha = _touch ? 1 : .7;
}
- (void)layoutSubviews {
    [super layoutSubviews];
    if (!_touch) {
        _origin = [self rest];
        [self place:_origin];
    }
}
- (void)read {
    CGPoint p = [_touch locationInView:self];
    float dx = float((p.x - _origin.x) / kReach), dy = float((p.y - _origin.y) / kReach);
    auto curve = [](float v, float dead) {
        const float t = sat((std::fabs(v) - dead) / (1 - dead));
        return std::copysign(t * (.6f + .4f * t), v);
    };
    _steer = curve(dx, .12f);
    const float v = curve(dy, .38f); // a wide band, so a hard carve does not tuck or brake by accident
    _tuck = mx(0, -v);
    _brake = mx(0, v);
    const float r = mx(1, std::hypot(dx, dy));
    [self place:CGPointMake(_origin.x + dx / r * kReach, _origin.y + dy / r * kReach)];
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    if (_touch)
        return;
    _touch = touches.anyObject;
    _origin = [_touch locationInView:self];
    [self read];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    if (_touch && [touches containsObject:_touch])
        [self read];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    if (_touch && [touches containsObject:_touch])
        [self letGo];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    [self touchesEnded:touches withEvent:e];
}
- (void)letGo {
    _touch = nil;
    _steer = _tuck = _brake = 0;
    _origin = [self rest];
    [UIView animateWithDuration:.14 animations:^{ [self place:self->_origin]; }];
}
@end

// A round button that reports being held. A tap that comes and goes between two frames still counts once.
@interface HoldButton : UIView
- (instancetype)initWithTitle:(NSString*)t name:(NSString*)name size:(CGFloat)size;
- (void)setTitle:(NSString*)t;
- (BOOL)take;
- (void)letGo;
@end
@implementation HoldButton {
    UILabel* _label;
    UITouch* _touch;
    BOOL _tap;
}
- (instancetype)initWithTitle:(NSString*)t name:(NSString*)name size:(CGFloat)size {
    if ((self = [super initWithFrame:CGRectMake(0, 0, size, size)])) {
        self.layer.cornerRadius = size / 2;
        self.layer.borderWidth = 1.5;
        self.layer.borderColor = tone(WHITE, .6).CGColor;
        _label = label(face(size > 80 ? 17 : 13), UIColor.whiteColor, NSTextAlignmentCenter);
        _label.numberOfLines = 2;
        _label.frame = self.bounds;
        [self addSubview:_label];
        [self setTitle:t];
        [self light:NO];
        self.isAccessibilityElement = YES;
        self.accessibilityLabel = name;
        self.accessibilityTraits = UIAccessibilityTraitButton | UIAccessibilityTraitAllowsDirectInteraction;
    }
    return self;
}
- (void)setTitle:(NSString*)t {
    setText(_label, t);
}
- (void)light:(BOOL)on {
    self.backgroundColor = on ? tone(ICE, .85) : tone(INK, .42);
    _label.textColor = on ? tone(INK) : UIColor.whiteColor;
}
// Thumbs miss. Accept touches a little outside the drawn circle.
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent*)e {
    return CGRectContainsPoint(CGRectInset(self.bounds, -5, -5), p);
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    if (_touch)
        return;
    _touch = touches.anyObject;
    _tap = YES;
    [self light:YES];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    if (_touch && [touches containsObject:_touch]) {
        _touch = nil;
        [self light:NO];
    }
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)e {
    [self touchesEnded:touches withEvent:e];
}
- (BOOL)take {
    const BOOL on = _touch || _tap;
    _tap = NO;
    return on;
}
- (void)letGo {
    _touch = nil;
    _tap = NO;
    [self light:NO];
}
@end

// Layers that only decorate must not swallow a thumb.
@interface PassView : UIView
@end
@implementation PassView
- (UIView*)hitTest:(CGPoint)p withEvent:(UIEvent*)e {
    UIView* v = [super hitTest:p withEvent:e];
    return v == self ? nil : v;
}
@end
@interface ShadeView : UIView
@end
@implementation ShadeView
+ (Class)layerClass {
    return CAGradientLayer.class;
}
@end
@interface PillLabel : UILabel
@end
@implementation PillLabel
- (CGSize)sizeThatFits:(CGSize)s {
    CGSize q = [super sizeThatFits:CGSizeMake(s.width - 28, s.height)];
    return CGSizeMake(q.width + 28, q.height + 14);
}
- (void)drawTextInRect:(CGRect)r {
    [super drawTextInRect:CGRectInset(r, 14, 0)];
}
@end
// Reserved regions are read during layout. UIKit then lays this view out again whenever the fold changes.
@interface RootView : UIView
@property(nonatomic, copy) void (^arrange)(void);
@property(nonatomic, copy) void (^touched)(void);
@end
@implementation RootView
- (void)layoutSubviews {
    [super layoutSubviews];
    if (self.arrange)
        self.arrange();
}
- (UIView*)hitTest:(CGPoint)p withEvent:(UIEvent*)e {
    if (e.type == UIEventTypeTouches && self.touched)
        self.touched();
    return [super hitTest:p withEvent:e];
}
- (void)safeAreaInsetsDidChange {
    [super safeAreaInsetsDidChange];
    [self setNeedsLayout];
}
@end

// ================================================================ the game screen
@interface GameViewController : UIViewController <MTKViewDelegate>
- (void)wake;
- (void)rest;
- (void)abandonExport;
@end
@implementation GameViewController {
    RootView* _root;
    MTKView* _stage;
    ShadeView *_topShade, *_menuShade;
    PassView *_hud, *_controls;
    UIView* _deck;
    StickView* _stick;
    HoldButton *_jump, *_duck, *_back, *_front;
    UIButton *_pauseButton, *_skip;
    UILabel *_score, *_gates, *_speed, *_clock, *_wait;
    PillLabel *_call, *_hint, *_arrow, *_notice;
    UIProgressView* _progress;
    UIScrollView* _menu;
    UIStackView* _list;
    CGRect _menuArea, _hudArea;
    BOOL _menuFill, _wide;
    int _menuFor;

    std::unique_ptr<World> _world;
    std::unique_ptr<Renderer> _r;
    std::unique_ptr<Game> _g;
    SnowAudio _audio;
    UIBatch _clean; // The picture is drawn without lettering. UIKit sets the type.
    Governor _gov;
    std::shared_ptr<replay::Job> _job;
    GCController* _controller;
    ControllerHaptics* _rumble;
    Pad _pad;
    UIImpactFeedbackGenerator *_soft, *_hard;
    NSArray<UIButton*>* _padRows; // pause choices a controller can step through, in Pad::rows order
    dispatch_queue_t _sound;
    BOOL _byPad, _ready, _awake, _vibrate, _demo, _stats;
    double _last, _power, _noticeUntil, _statT;
    int _frames, _dw, _dh;
}
- (BOOL)prefersStatusBarHidden {
    return YES;
}
- (BOOL)prefersHomeIndicatorAutoHidden {
    return _ready && _g->mode == M_RIDE;
}
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures {
    return UIRectEdgeAll; // one stray swipe must not leave the run
}
- (void)loadView {
    _root = [RootView new];
    _root.backgroundColor = tone({.05f, .085f, .14f});
    _root.multipleTouchEnabled = YES;
    self.view = _root;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    _menuFor = -1;
#ifdef DEBUG
    NSArray* args = NSProcessInfo.processInfo.arguments;
    _demo = [args containsObject:@"--demo"]; // the self-test rider takes the controls
    _stats = _demo || [args containsObject:@"--stats"];
#endif
    _stage = [[MTKView alloc] initWithFrame:CGRectZero device:MTLCreateSystemDefaultDevice()];
    _stage.colorPixelFormat = F_OUT;
    _stage.depthStencilPixelFormat = MTLPixelFormatInvalid;
    _stage.preferredFramesPerSecond = 60;
    _stage.paused = YES;
    _stage.userInteractionEnabled = NO;
    _stage.isAccessibilityElement = NO;
    [_root addSubview:_stage];

    _topShade = [ShadeView new];
    _menuShade = [ShadeView new];
    for (ShadeView* s in @[ _topShade, _menuShade ]) {
        s.userInteractionEnabled = NO;
        s.alpha = 0;
        [_root addSubview:s];
    }
    ((CAGradientLayer*)_topShade.layer).colors = @[ (id)tone(INK, .62).CGColor, (id)tone(INK, 0).CGColor ];
    ((CAGradientLayer*)_menuShade.layer).colors =
        @[ (id)tone(INK, .92).CGColor, (id)tone(INK, .74).CGColor, (id)tone(INK, 0).CGColor ];
    _deck = [UIView new];
    _deck.backgroundColor = tone(INK);
    _deck.hidden = YES;
    [_root addSubview:_deck];

    _hud = [PassView new];
    _hud.alpha = 0;
    [_root addSubview:_hud];
    _score = label(face(30), UIColor.whiteColor);
    _gates = label(face(14), UIColor.whiteColor);
    _speed = label(face(30), UIColor.whiteColor, NSTextAlignmentRight);
    _clock = label(face(14), UIColor.whiteColor, NSTextAlignmentRight);
    _progress = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    _progress.progressTintColor = UIColor.whiteColor;
    _progress.trackTintColor = tone(WHITE, .3);
    _progress.accessibilityLabel = @"Distance down the course";
    for (UIView* v in @[ _score, _gates, _speed, _clock, _progress ])
        [_hud addSubview:v];
    _call = [self pill:18 on:_hud];
    _hint = [self pill:15 on:_hud];
    _arrow = [self pill:15 on:_hud];
    _notice = [self pill:15 on:_root];

    _controls = [PassView new];
    _controls.multipleTouchEnabled = YES;
    _controls.hidden = YES;
    [_root addSubview:_controls];
    _stick = [StickView new];
    _jump = [[HoldButton alloc] initWithTitle:@"Jump" name:@"Jump. Hold to crouch, let go to jump." size:96];
    _duck = [[HoldButton alloc] initWithTitle:@"Duck" name:@"Duck. Hold to stay low and go faster." size:66];
    _back = [[HoldButton alloc] initWithTitle:@"Back\nflip" name:@"Backflip" size:66];
    _front = [[HoldButton alloc] initWithTitle:@"Front\nflip" name:@"Frontflip" size:66];
    for (UIView* v in @[ _stick, _jump, _back, _duck, _front ])
        [_controls addSubview:v];
    __weak GameViewController* me = self;
    _pauseButton = [self round:@"pause.fill" name:@"Pause" act:^{ [me perform:A_PAUSE]; }];
    _skip = [self round:@"forward.end.fill" name:@"Skip replay" act:^{ [me perform:A_SKIP]; }];

    _menu = [UIScrollView new];
    _menu.alwaysBounceVertical = NO;
    _menu.showsHorizontalScrollIndicator = NO; // its accessibility element would sit over the buttons
    _menu.indicatorStyle = UIScrollViewIndicatorStyleWhite;
    _menu.hidden = YES;
    _list = [UIStackView new];
    _list.axis = UILayoutConstraintAxisVertical;
    _list.alignment = UIStackViewAlignmentLeading;
    _list.spacing = 10;
    [_menu addSubview:_list];
    [_root addSubview:_menu];
    _wait = label(face(17, false), tone(WHITE, .8), NSTextAlignmentCenter);
    _wait.text = @"Raising the mountain";
    _wait.numberOfLines = 0;
    [_root addSubview:_wait];
    [_root bringSubviewToFront:_notice];
    _root.arrange = ^{ [me arrange]; };
    _root.touched = ^{ [me usePad:NO]; };
    [self registerForTraitChanges:@[ UITraitPreferredContentSizeCategory.class ]
                      withHandler:^(id<UITraitEnvironment>, UITraitCollection*) {
                        GameViewController* s = me;
                        if (s) {
                            s->_menuFor = -1;
                            [s refreshMenu];
                        }
                      }];

    NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
    _world = std::make_unique<World>();
    _r = std::make_unique<Renderer>();
    _g = std::make_unique<Game>();
    _g->best = {(long)[d integerForKey:kScore], [d floatForKey:kTime], false};
    _g->muted = [d boolForKey:kMute];
    _g->firstRun = ![d boolForKey:kRidden];
    _vibrate = ![d boolForKey:kSkipRumble];
    _soft = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleSoft];
    _hard = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleHeavy];
    // Ambient: other music keeps playing and the silent switch is respected.
    [AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryAmbient error:nil];
    _sound = dispatch_queue_create("com.schwarznet.downhill.session", DISPATCH_QUEUE_SERIAL);
    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    for (NSString* name in @[
             GCControllerDidConnectNotification, GCControllerDidDisconnectNotification,
             GCControllerDidBecomeCurrentNotification
         ])
        [center addObserver:self selector:@selector(controllerChanged:) name:name object:nil];
    [center addObserver:self
               selector:@selector(interrupted:)
                   name:AVAudioSessionInterruptionNotification
                 object:nil];

    id<MTLDevice> dev = _stage.device;
    if (!dev) {
        _wait.text = @"Downhill needs a GPU with Metal.";
        return;
    }
    World* world = _world.get();
    Renderer* r = _r.get();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      const bool ok = r->init(world, dev);
      dispatch_async(dispatch_get_main_queue(), ^{
        GameViewController* s = me;
        if (!s)
            return;
        if (ok)
            [s begin];
        else {
            NSLog(@"Downhill: %s", r->err.c_str());
            s->_wait.text = [@"Downhill cannot start.\n" stringByAppendingString:str(r->err)];
            [s->_root setNeedsLayout];
        }
      });
    });
}
- (void)begin {
    _g->boot(_world.get());
    _stage.delegate = self;
    [_wait removeFromSuperview];
    _wait = nil;
    _ready = YES;
    [self findController];
    [self refreshMenu];
    if (_awake)
        [self wake];
    if (_demo)
        [self perform:A_START];
}
- (PillLabel*)pill:(CGFloat)size on:(UIView*)parent {
    PillLabel* p = [PillLabel new];
    p.font = face(size);
    p.textColor = UIColor.whiteColor;
    p.textAlignment = NSTextAlignmentCenter;
    p.numberOfLines = 0;
    p.backgroundColor = tone(INK, .82);
    p.layer.cornerRadius = 10;
    p.layer.masksToBounds = YES;
    p.alpha = 0;
    [parent addSubview:p];
    return p;
}
- (UIButton*)round:(NSString*)symbol name:(NSString*)name act:(void (^)(void))act {
    UIButtonConfiguration* c = UIButtonConfiguration.filledButtonConfiguration;
    c.image = [UIImage systemImageNamed:symbol];
    c.baseBackgroundColor = tone(INK, .5);
    c.baseForegroundColor = UIColor.whiteColor;
    c.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    UIButton* b = [UIButton buttonWithConfiguration:c
                                      primaryAction:[UIAction actionWithHandler:^(UIAction*) { act(); }]];
    b.accessibilityLabel = name;
    b.hidden = YES;
    [_root addSubview:b];
    return b;
}

// ------------------------------------------------ layout
- (void)arrange {
    const CGRect all = _root.bounds;
    if (all.size.width < 1 || all.size.height < 1)
        return;
    const CGRect safe = UIEdgeInsetsInsetRect(all, _root.safeAreaInsets);
    CGRect fold = CGRectNull;
    if (@available(iOS 27.1, *))
        for (UIViewReservedRegion* q in [_root reservedRegionsOfKind:UIViewReservedRegionKind.divisionRegionKind])
            if (q.active && CGRectIntersectsRect(q.frame, all))
                fold = q.frame;
    const bool folded = !CGRectIsNull(fold);
    // Standing half open on a table: the mountain fills the upright half and the controls take the flat one.
    const bool table = folded && fold.size.width > fold.size.height;
    const bool book = folded && !table;
    const CGRect stage = table ? CGRectMake(0, 0, all.size.width, CGRectGetMinY(fold)) : all;
    if (!CGRectEqualToRect(stage, _stage.frame)) {
        // A new shape mid-run: hold the ride until both hands are back in place.
        if (_ready && !_demo && !CGRectIsEmpty(_stage.frame) && _g->mode == M_RIDE)
            [self perform:A_PAUSE];
        _stage.frame = stage;
    }
    _deck.hidden = !table;
    if (table)
        _deck.frame = CGRectMake(0, CGRectGetMinY(fold), all.size.width, all.size.height - CGRectGetMinY(fold));

    const CGFloat pad = 16;
    const CGRect picture = CGRectInset(CGRectIntersection(safe, stage), pad, 10);
    CGRect hands = CGRectInset(safe, pad, 10);
    if (table) {
        const CGFloat top = CGRectGetMaxY(fold) + 8;
        hands = CGRectMake(hands.origin.x, top, hands.size.width, CGRectGetMaxY(hands) - top);
    }
    const CGRect still = hands; // menus stay inside the safe area
    // The safe area gives up the whole edge beside the camera. Down where the thumbs are, use it if it is clear.
    if (@available(iOS 27.1, *)) {
        const CGFloat floor = std::max(CGRectGetMinY(hands), CGRectGetMaxY(hands) - all.size.height * .55);
        CGRect low = CGRectMake(pad, floor, all.size.width - 2 * pad, CGRectGetMaxY(hands) - floor);
        bool clear = true;
        for (UIViewReservedRegion* q in [_root reservedRegionsOfKind:UIViewReservedRegionKind.occlusionRegionKind])
            if (q.active && CGRectIntersectsRect(q.frame, low))
                clear = false;
        if (clear) {
            if (!table)
                hands = CGRectUnion(low, CGRectMake(low.origin.x, hands.origin.y, 1, 1));
            else
                hands = low;
        }
    }
    _hudArea = picture;
    _topShade.frame = CGRectMake(0, 0, stage.size.width, CGRectGetMinY(picture) + 96);
    _hud.frame = _root.bounds;
    _controls.frame = _root.bounds;

    // HUD: score on the left, speed on the right, pause in the corner.
    const CGFloat L = CGRectGetMinX(picture), R = CGRectGetMaxX(picture), T = CGRectGetMinY(picture), b = 48;
    _pauseButton.frame = CGRectMake(R - b, T, b, b);
    _skip.frame = _pauseButton.frame;
    const CGFloat col = std::min<CGFloat>(180, (picture.size.width - b - 20) / 2);
    _score.frame = CGRectMake(L, T, col, 34);
    _gates.frame = CGRectMake(L, T + 33, col, 20);
    _speed.frame = CGRectMake(R - b - 12 - col, T, col, 34);
    _clock.frame = CGRectMake(R - b - 12 - col, T + 33, col, 20);
    const CGFloat room = (CGRectGetMinX(_speed.frame) + 60) - (CGRectGetMinX(_score.frame) + col);
    const bool inlineBar = room > 200;
    const CGFloat bar = inlineBar ? std::min<CGFloat>(320, room - 40) : picture.size.width;
    _progress.frame =
        CGRectMake(inlineBar ? CGRectGetMidX(picture) - bar / 2 : L, inlineBar ? T + 16 : T + 62, bar, 4);

    // Hands: the stick owns the left side, the buttons sit under the right thumb.
    const CGFloat H = CGRectGetMaxY(hands), X = CGRectGetMaxX(hands);
    const CGFloat reach = std::min<CGFloat>(hands.size.height, table ? 1e4 : std::max<CGFloat>(200, all.size.height * .55));
    const CGFloat half = book ? CGRectGetMinX(fold) - hands.origin.x : hands.size.width / 2 - 12;
    _stick.frame = CGRectMake(hands.origin.x, H - reach, half, reach);
    _jump.center = CGPointMake(X - 56, H - 56);
    // Back flip, duck and front flip fan round the jump button, a thumb's roll apart.
    const CGFloat fan = 100, diagonal = fan * std::sqrt(.5);
    _back.center = CGPointMake(X - 56 - fan, H - 56);
    _duck.center = CGPointMake(X - 56 - diagonal, H - 56 - diagonal);
    _front.center = CGPointMake(X - 56, H - 56 - fan);

    // Menus: beside the picture when there is width for it, along the bottom when there is not, and on the
    // flat half when the phone is standing. Text never runs across the fold.
    _wide = all.size.width > all.size.height * 1.05 && !table;
    if (table) {
        _menuArea = still;
        _menuFill = YES;
    } else if (_wide || book) {
        const CGFloat w = book ? CGRectGetMinX(fold) - 12 - still.origin.x
                               : std::min<CGFloat>(440, still.size.width * .56);
        _menuArea = CGRectMake(still.origin.x, still.origin.y, w, still.size.height);
        _menuFill = NO;
    } else {
        _menuArea = CGRectMake(CGRectGetMidX(still) - std::min<CGFloat>(520, still.size.width) / 2, still.origin.y,
                               std::min<CGFloat>(520, still.size.width), still.size.height);
        _menuFill = NO;
    }
    CAGradientLayer* g = (CAGradientLayer*)_menuShade.layer;
    const bool side = _wide || book;
    g.startPoint = side ? CGPointMake(0, .5) : CGPointMake(.5, 1);
    g.endPoint = side ? CGPointMake(1, .5) : CGPointMake(.5, 0);
    _wait.frame = CGRectInset(picture, 20, 20);
    [self placeMenu];
}
- (void)placeMenu {
    const bool shown = !_menu.hidden && _list.arrangedSubviews.count;
    _menuShade.alpha = shown && _deck.hidden ? 1 : 0; // the flat half of a standing phone is already dark
    if (!shown)
        return;
    const CGFloat w = _menuArea.size.width;
    CGSize fit = [_list systemLayoutSizeFittingSize:CGSizeMake(w, 0)
                      withHorizontalFittingPriority:UILayoutPriorityRequired
                            verticalFittingPriority:UILayoutPriorityFittingSizeLevel];
    const CGFloat h = std::min(fit.height, _menuArea.size.height);
    _menu.frame = CGRectMake(_menuArea.origin.x,
                             _menuFill ? _menuArea.origin.y + (_menuArea.size.height - h) / 2
                                       : CGRectGetMaxY(_menuArea) - h - (_menuArea.size.height - h) * (_wide ? .35 : 0),
                             w, h);
    _menu.contentSize = CGSizeMake(w, fit.height);
    _list.frame = CGRectMake(0, 0, w, fit.height);
    const CGRect s = _stage.frame;
    if (!_menuFill)
        _menuShade.frame = ((CAGradientLayer*)_menuShade.layer).startPoint.y == 1
                               ? CGRectMake(0, std::max<CGFloat>(0, CGRectGetMinY(_menu.frame) - 110), s.size.width,
                                            CGRectGetMaxY(s) - std::max<CGFloat>(0, CGRectGetMinY(_menu.frame) - 110))
                               : CGRectMake(0, 0, CGRectGetMaxX(_menuArea) + 130, s.size.height);
}

// ------------------------------------------------ menus
- (UIButton*)choice:(NSString*)title symbol:(NSString*)symbol main:(BOOL)main act:(void (^)(void))act {
    UIButtonConfiguration* c = UIButtonConfiguration.filledButtonConfiguration;
    c.attributedTitle = [[NSAttributedString alloc] initWithString:title
                                                        attributes:@{NSFontAttributeName : menuFace(main ? 19 : 15)}];
    if (symbol)
        c.image = [UIImage systemImageNamed:symbol
                          withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:main ? 16 : 13]];
    c.imagePadding = 8;
    c.baseBackgroundColor = main ? UIColor.whiteColor : tone(WHITE, .17);
    c.baseForegroundColor = main ? tone(INK) : UIColor.whiteColor;
    c.background.cornerRadius = 12;
    c.cornerStyle = UIButtonConfigurationCornerStyleFixed;
    c.contentInsets = main ? NSDirectionalEdgeInsetsMake(13, 24, 13, 24) : NSDirectionalEdgeInsetsMake(11, 13, 11, 13);
    UIButton* b = [UIButton buttonWithConfiguration:c
                                      primaryAction:[UIAction actionWithHandler:^(UIAction*) { act(); }]];
    [b.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    return b;
}
- (void)line:(NSArray<UIView*>*)views {
    UIStackView* s = [[UIStackView alloc] initWithArrangedSubviews:views];
    s.spacing = 8;
    [_list addArrangedSubview:s];
}
- (UILabel*)say:(NSString*)t font:(UIFont*)f color:(UIColor*)c {
    UILabel* l = label(f, c);
    l.numberOfLines = 0;
    l.text = t;
    [_list addArrangedSubview:l];
    return l;
}
- (void)replayChoices {
    if (!_g->reel.best)
        return;
    __weak GameViewController* me = self;
    [self line:@[
        [self choice:@"Replay" symbol:@"play.fill" main:NO act:^{ [me perform:A_WATCH]; }],
        [self choice:@"16:9" symbol:@"square.and.arrow.up" main:NO act:^{ [me perform:A_SAVE]; }],
        [self choice:@"9:16" symbol:@"square.and.arrow.up" main:NO act:^{ [me perform:A_PORTRAIT]; }]
    ]];
    UIStackView* row = (UIStackView*)_list.arrangedSubviews.lastObject;
    row.arrangedSubviews[1].accessibilityLabel = @"Share widescreen video";
    row.arrangedSubviews[2].accessibilityLabel = @"Share vertical video";
}
- (void)refreshMenu {
    if (!_ready)
        return;
    const int now = _job ? 100 : (int)_g->mode;
    if (_menuFor == now)
        return;
    _menuFor = now;
    const bool riding = _g->mode == M_RIDE, watching = _g->mode == M_REPLAY, idle = !riding && !watching && !_job;
    for (UIView* v in _list.arrangedSubviews.copy)
        [v removeFromSuperview];
    _padRows = nil;
    _menu.hidden = !idle;
    _pauseButton.hidden = !riding;
    _skip.hidden = !watching;
    [self showControls];
    UIApplication.sharedApplication.idleTimerDisabled = riding || watching || _job;
    [self setNeedsUpdateOfHomeIndicatorAutoHidden];
    if (!idle) {
        [self placeMenu];
        return;
    }
    __weak GameViewController* me = self;
    const Sim& s = _g->sim;
    const Best& best = _g->best;
    if (_g->mode == M_TITLE) {
        UILabel* name = [self say:@"DOWNHILL"
                             font:[UIFont fontWithName:@"Futura-Medium" size:52] ?: face(52)
                            color:UIColor.whiteColor];
        name.numberOfLines = 1;
        name.adjustsFontSizeToFitWidth = YES;
        name.accessibilityTraits = UIAccessibilityTraitHeader;
        [self say:str(COURSE) font:menuFace(18) color:tone(ICE)];
        [self say:@"Steer through the blue gates, hit the jumps, land facing downhill."
             font:menuFace(15, false)
            color:UIColor.whiteColor];
        [self line:@[
            [self choice:@"Start run" symbol:nil main:YES act:^{ [me perform:A_START]; }],
            [self choice:@"Quit" symbol:@"xmark" main:NO act:^{ [me perform:A_QUIT]; }]
        ]];
        if (best.score > 0)
            [self say:[NSString stringWithFormat:@"Personal best  %@  ·  %@", str(Sim::commas(best.score)),
                                                 str(UI::clockS(best.time))]
                 font:menuFace(14)
                color:UIColor.whiteColor];
    } else if (_g->mode == M_PAUSE) {
        [self say:@"Paused" font:menuFace(30) color:UIColor.whiteColor].accessibilityTraits = UIAccessibilityTraitHeader;
        _padRows = @[
            [self choice:@"Resume" symbol:@"play.fill" main:YES act:^{ [me perform:A_RESUME]; }],
            [self choice:@"Restart" symbol:@"arrow.counterclockwise" main:NO act:^{ [me perform:A_RESTART]; }],
            [self choice:_g->muted ? @"Sound off" : @"Sound on"
                  symbol:_g->muted ? @"speaker.slash.fill" : @"speaker.wave.2.fill"
                    main:NO
                     act:^{ [me perform:A_MUTE]; }],
            [self choice:@"Quit run" symbol:@"xmark" main:NO act:^{ [me perform:A_QUIT]; }]
        ];
        for (UIButton* b in _padRows) {
            b.layer.cornerRadius = 12;
            b.layer.borderColor = tone(ICE).CGColor;
        }
        [self line:@[ _padRows[0], _padRows[1] ]];
        [self line:@[
            _padRows[2],
            [self choice:_vibrate ? @"Vibration on" : @"Vibration off"
                  symbol:nil
                    main:NO
                     act:^{ [me toggleVibration]; }]
        ]];
        [self line:@[ _padRows[3] ]];
        [self replayChoices];
        [self say:@"Drag to carve, down to brake. Hold Duck for speed. Hold Jump and let go at the lip. In the air, "
                  @"drag to spin, hold Grab, or flip."
             font:menuFace(13, false)
            color:tone(WHITE, .85)];
    } else {
        [self say:_g->best.fresh ? @"Personal best" : @"Run complete" font:menuFace(16) color:tone(ICE)];
        [self say:str(Sim::commas(s.score)) font:menuFace(40) color:UIColor.whiteColor];
        auto pair = [](NSString* a, NSString* b) { return [NSString stringWithFormat:@"%@  %@", a, b]; };
        NSMutableArray* facts = [NSMutableArray array];
        [facts addObject:pair(str(UI::clockS(s.clock)), @"time")];
        [facts addObject:[NSString stringWithFormat:@"%d of %d  gates", s.gatesHit, NGATE]];
        [facts addObject:[NSString stringWithFormat:@"%d  %@", s.crashes, s.crashes == 1 ? @"fall" : @"falls"]];
        [facts addObject:[NSString stringWithFormat:@"%d km/h  top", (int)std::lround(s.maxSpeed * 3.6f)]];
        [self say:[facts componentsJoinedByString:@"   ·   "] font:menuFace(14, false) color:UIColor.whiteColor];
        if (s.bestTrick)
            [self say:[NSString stringWithFormat:@"Best trick  %@  +%@", str(s.bestName), str(Sim::commas(s.bestTrick))]
                 font:menuFace(14)
                color:tone(ICE)];
        [self line:@[
            [self choice:@"Ride again" symbol:nil main:YES act:^{ [me perform:A_START]; }],
            [self choice:@"Quit" symbol:@"xmark" main:NO act:^{ [me perform:A_QUIT]; }]
        ]];
        [self replayChoices];
    }
    [_root setNeedsLayout];
    [_root layoutIfNeeded];
    [_menu setContentOffset:CGPointZero];
    UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification, _list.arrangedSubviews.firstObject);
}
- (void)toggleVibration {
    _vibrate = !_vibrate;
    [_rumble cancel];
    _rumble = nil;
    [NSUserDefaults.standardUserDefaults setBool:!_vibrate forKey:kSkipRumble];
    _menuFor = -1;
    [self refreshMenu];
}
// Whichever was used last is in charge. A controller that is merely connected must not hide the touch controls.
- (void)usePad:(BOOL)on {
    if (_byPad == on)
        return;
    _byPad = on;
    [_stick letGo];
    for (HoldButton* b in @[ _jump, _duck, _back, _front ])
        [b letGo];
    [self showControls];
}
- (void)showControls {
    _controls.hidden = !_ready || _g->mode != M_RIDE || _byPad || _demo || _job;
}
- (void)notice:(NSString*)text seconds:(double)t {
    setText(_notice, text);
    const CGRect a = _hudArea;
    CGSize s = [_notice sizeThatFits:CGSizeMake(std::min<CGFloat>(420, a.size.width - 120), 200)];
    _notice.frame = CGRectMake(CGRectGetMidX(a) - s.width / 2, a.origin.y + 4, s.width, s.height);
    _notice.alpha = 1;
    _noticeUntil = nowS() + t;
}

// ------------------------------------------------ actions
- (void)letGo {
    [_stick letGo];
    for (HoldButton* b in @[ _jump, _duck, _back, _front ])
        [b letGo];
    _pad.reset(readPad(_controller.extendedGamepad));
}
- (void)perform:(Act)a {
    if (!_ready || _job)
        return;
    if (a == A_SAVE || a == A_PORTRAIT) {
        [self share:a == A_PORTRAIT];
        return;
    }
    const Mode old = _g->mode;
    const bool muted = _g->muted;
    if (a == A_PAUSE)
        _g->pause();
    else if (a == A_QUIT) { // a run quits to the title, and the title quits the app
        if (_g->mode == M_TITLE) {
            [self close];
            return;
        }
        if (_g->mode == M_PAUSE || _g->mode == M_RESULTS)
            _g->home();
    }
    else
        _g->act(a);
    if (muted != _g->muted) {
        [NSUserDefaults.standardUserDefaults setBool:_g->muted forKey:kMute];
        _menuFor = -1;
    }
    if (old != _g->mode || a == A_RESTART)
        [self letGo];
    [self refreshMenu];
}
// Fade out first, so that closing does not look like a crash.
- (void)close {
    _root.userInteractionEnabled = NO;
    [self rest];
    [NSUserDefaults.standardUserDefaults synchronize];
    [UIView animateWithDuration:.3
        animations:^{ self->_root.alpha = 0; }
        completion:^(BOOL) {
          _exit(0); // skip global destructors, the GPU may still be finishing a frame
        }];
}
- (void)share:(BOOL)tall {
    if (!_g->reel.best || (_g->mode != M_RESULTS && _g->mode != M_PAUSE))
        return;
    NSString* dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"Replays"];
    NSFileManager* files = NSFileManager.defaultManager;
    [files removeItemAtPath:dir error:nil]; // only our own finished exports
    if (![files createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil]) {
        [self notice:@"There is no room to save a replay." seconds:5];
        return;
    }
    NSString* path = [dir stringByAppendingPathComponent:tall ? @"Downhill vertical.mp4" : @"Downhill.mp4"];
    auto film = _g->reel.best;
    auto job = std::make_shared<replay::Job>();
    _job = job;
    [self refreshMenu];
    Renderer* r = _r.get();
    // The main thread hands off the renderer until the worker returns it.
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      const bool ok = job->write(*r, film, path, tall);
      dispatch_async(dispatch_get_main_queue(), ^{
        self->_job.reset();
        self->_dw = 0; // the export changed the render size
        self->_g->reel.restoreTracks(self->_g->sim);
        self->_last = nowS();
        self->_notice.alpha = 0;
        [self refreshMenu];
        if (!ok) {
            [self notice:job->cancel.load() ? @"Export canceled" : str(job->error) seconds:5];
            return;
        }
        UIActivityViewController* sheet =
            [[UIActivityViewController alloc] initWithActivityItems:@[ [NSURL fileURLWithPath:path] ]
                                              applicationActivities:nil];
        sheet.popoverPresentationController.sourceView = self->_menu;
        sheet.popoverPresentationController.sourceRect = self->_menu.bounds;
        [self presentViewController:sheet animated:YES completion:nil];
      });
    });
}
- (void)abandonExport {
    if (_job)
        _job->cancel.store(true);
}
- (void)startSound {
    dispatch_async(_sound, ^{ // activating the session can block for a while
      [AVAudioSession.sharedInstance setActive:YES error:nil];
      dispatch_async(dispatch_get_main_queue(), ^{
        if (self->_awake && self->_ready)
            self->_audio.start();
      });
    });
}
- (void)wake {
    _awake = YES;
    if (!_ready)
        return;
    [self startSound];
    _last = nowS();
    _stage.paused = NO;
}
- (void)rest {
    _awake = NO;
    _stage.paused = YES;
    if (!_ready)
        return;
    [_rumble cancel];
    _rumble = nil;
    [self letGo];
    _g->pause();
    [self refreshMenu];
    _audio.stop();
}
- (void)interrupted:(NSNotification*)n {
    const bool began = [n.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue] ==
                       AVAudioSessionInterruptionTypeBegan;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (began)
          self->_audio.stop();
      else
          [self startSound];
    });
}

// ------------------------------------------------ game controllers
- (void)findController {
    GCController* found = GCController.current.extendedGamepad ? GCController.current : nil;
    if (!found)
        for (GCController* c in GCController.controllers)
            if (c.extendedGamepad)
                found = c;
    if (found == _controller)
        return;
    [_rumble cancel];
    _rumble = nil;
    _controller.extendedGamepad.valueChangedHandler = nil;
    _controller = found;
    if (!found)
        [self usePad:NO];
    _pad.reset(readPad(found.extendedGamepad));
    found.handlerQueue = dispatch_get_main_queue();
    __weak GameViewController* me = self;
    found.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad* p, GCControllerElement*) {
      GameViewController* s = me;
      if (s && p.controller == s->_controller && s->_pad.sample(readPad(p)))
          [s usePad:YES];
    };
    [self showControls];
}
- (void)controllerChanged:(NSNotification*)n {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!self->_ready)
          return;
      if (self->_byPad && [n.name isEqualToString:GCControllerDidDisconnectNotification] && n.object == self->_controller)
          [self perform:A_PAUSE];
      [self findController];
    });
}

// ------------------------------------------------ the frame
- (void)feel:(const Pulse&)p {
    if (!_vibrate || !(p.hit || p.landing > .05f) || _g->mode != M_RIDE)
        return;
    if (_byPad && _controller.haptics) {
        if (!_rumble)
            _rumble = [[ControllerHaptics alloc] initWithDevice:_controller.haptics];
        [_rumble impact:p.landing collision:p.hit];
    } else if (p.hit)
        [_hard impactOccurred];
    else
        [_soft impactOccurredWithIntensity:.3 + .7 * p.landing];
}
- (void)drawHUD {
    const Sim& s = _g->sim;
    const bool on = _g->mode == M_RIDE, riding = on && s.phase == RIDE && s.tumbleT <= 0;
    _hud.alpha = on ? _g->hudA : 0;
    _topShade.alpha = on ? _g->hudA : 0;
    if (!on)
        return;
    setText(_score, str(Sim::commas(s.score)));
    setText(_gates, s.mult() > 1
                        ? [NSString stringWithFormat:@"×%.1f   %d of %d gates", s.mult(), s.gatesHit, NGATE]
                        : [NSString stringWithFormat:@"%d of %d gates", s.gatesHit, NGATE]);
    setText(_speed, [NSString stringWithFormat:@"%d", (int)std::lround(s.spd * 3.6f)]);
    setText(_clock, [@"km/h   " stringByAppendingString:str(UI::clockS(s.clock))]);
    _progress.progress = sat(s.p.z / Z_FINISH);
    [_jump setTitle:s.air ? @"Grab" : @"Jump"];

    const CGFloat mid = CGRectGetMidX(_hudArea), top = CGRectGetMaxY(_progress.frame) + 14;
    auto put = [&](PillLabel* l, NSString* t, float alpha, CGFloat y, int side) {
        l.alpha = alpha;
        if (alpha <= 0)
            return;
        setText(l, t);
        const CGSize q = [l sizeThatFits:CGSizeMake(std::min<CGFloat>(440, self->_hudArea.size.width), 200)];
        const CGFloat x = side < 0   ? self->_hudArea.origin.x
                          : side > 0 ? CGRectGetMaxX(self->_hudArea) - q.width
                                     : mid - q.width / 2;
        l.frame = CGRectMake(x, y, q.width, q.height);
    };
    NSString* call = nil;
    float callA = 0;
    if (riding && s.air && s.big && s.airT > .28f && (s.call.t > .7f || s.call.t > s.airT)) {
        const int half = (int)std::lround(std::fabs(s.spin) / PI),
                  turns = s.flipN ? std::max(1, (int)std::lround(std::fabs(s.flip) / (2 * PI))) : 0;
        std::string n = Sim::trickName(s.spin, half, turns, s.flipDir > 0, s.grabT > .20f);
        call = [NSString stringWithFormat:@"%@   %.1f s", str(n.empty() ? "Air" : n), s.airT];
        callA = ss(.28f, .40f, s.airT);
    } else if (s.call.t < 2.1f && !s.call.a.empty()) {
        call = s.call.b.empty() ? str(s.call.a) : [NSString stringWithFormat:@"%@   %@", str(s.call.a), str(s.call.b)];
        callA = ss(0, .10f, s.call.t) * (1 - ss(1.7f, 2.1f, s.call.t));
    }
    _call.textColor = s.call.tone == 2 && !s.air ? tone(WARM) : UIColor.whiteColor;
    put(_call, call, callA, top, 0);

    // Point to the next gate only when it has left the picture.
    float off = 0, lateral = 0;
    if (riding && s.nextGate < NGATE) {
        const Gate& main = s.W->gates[s.nextGate];
        const Gate& g = s.nextGate == FORK_GATE && std::fabs(s.p.x - s.W->alternate.x) < std::fabs(s.p.x - main.x)
                            ? s.W->alternate
                            : main;
        const Cam cam = _g->lens(float(_stage.bounds.size.width / std::max<CGFloat>(1, _stage.bounds.size.height)));
        const V3 d = v3(g.x, g.y + 1.2f, g.z) - cam.p, e = v3(g.x, s.p.y, g.z) - s.p;
        const float f = dot(d, cam.f), l = dot(d, cam.r);
        lateral = dot(e, rightOf(s.dir));
        if (f < .5f || std::fabs(l) > f * cam.tanH * .95f)
            off = l < 0 ? -1 : 1;
        put(_arrow,
            [NSString stringWithFormat:off < 0 ? @"←  Gate %d m" : @"Gate %d m  →", (int)std::lround(len(e))],
            std::fabs(off), CGRectGetMinY(_hudArea) + _hudArea.size.height * .34, off < 0 ? -1 : 1);
    } else
        _arrow.alpha = 0;

    NSString* hint = nil;
    if (riding && s.offLine)
        hint = lateral < 0 ? @"Off the line. Steer left, back to the gates."
                           : @"Off the line. Steer right, back to the gates.";
    else if (riding && s.p.z > 399 && s.p.z < 477 && s.nextGate <= FORK_GATE)
        hint = @"Gate 8:  gold left for air,  blue right for speed";
    else if (_g->firstRun && s.phase == RIDE && !_byPad) {
        if (s.clock < 5.5f)
            hint = @"Drag on the left to carve. Hold Duck for speed.";
        else if (s.p.z > 112 && s.p.z < 172)
            hint = @"Hold Jump to crouch. Let go at the blue line.";
        else if (s.p.z >= 172 && s.p.z < 268 && s.air && s.big && !s.flipN)
            hint = @"Tap a flip, or hold Grab";
        else if (s.p.z > 268 && s.p.z < 330)
            hint = @"Big jump ahead. Drag sideways in the air to spin.";
    }
    put(_hint, hint, hint ? 1 : 0, top + 46, 0);
}
- (void)mtkView:(MTKView*)v drawableSizeWillChange:(CGSize)s {
}
- (void)drawInMTKView:(MTKView*)v {
    if (!_ready)
        return;
    const double t = nowS();
    if (_job) {
        if (_pad.taps & PadReport::Back)
            _job->cancel.store(true);
        [self notice:[NSString stringWithFormat:@"Making your replay   %d%%", _job->progress.load()] seconds:1];
        return;
    }
    if (_notice.alpha > 0 && _noticeUntil < t)
        _notice.alpha = 0;
    const float dt = float(t - _last);
    _last = t;
    if (t > _power) { // spend less when the battery or the phone's temperature asks for it
        _power = t + 4;
        NSProcessInfo* info = NSProcessInfo.processInfo;
        const auto heat = info.thermalState;
        _gov.limit(heat >= NSProcessInfoThermalStateCritical  ? 8
                   : heat >= NSProcessInfoThermalStateSerious ? 6
                   : info.lowPowerModeEnabled                 ? 5
                                                              : 2);
    }
    Input in;
    in.steer = _stick.steer;
    in.up = [_duck take] ? 1 : _stick.tuck;
    in.brake = _stick.brake;
    in.jump = [_jump take];
    in.flip = float([_front take]) - float([_back take]);
    if (_controller) {
        const Act a = _pad.frame(_g->mode, _g->modeT, in);
        _pad.row = std::min(_pad.row, 3);
        if (a != A_NONE)
            [self perform:a == A_FULL ? A_QUIT : a]; // with no full screen here, Quit is the fourth row
        for (NSUInteger i = 0; i < _padRows.count; i++)
            _padRows[i].layer.borderWidth = _byPad && _g->mode == M_PAUSE && (int)i == _pad.row ? 3 : 0;
        if (_job)
            return;
    }
    if (_demo)
        in = autopilot(_g->sim, true);
    const Mode before = _g->mode;
    const bool scored = _g->tick(dt, in);
    if (before != _g->mode)
        [self letGo];
    if (scored && !_demo) {
        const Sim& s = _g->sim;
        NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
        [d setBool:YES forKey:kRidden];
        const bool fresh = s.score > _g->best.score;
        if (fresh) {
            _g->best = {s.score, s.clock, true};
            [d setInteger:s.score forKey:kScore];
            [d setFloat:s.clock forKey:kTime];
        }
        _g->best.fresh = fresh;
    }
    if (before != _g->mode)
        [self refreshMenu];
    const Sim& s = _g->sim;
    const Pulse& p = _g->heard;
    if (_stats && p.landing > 0)
        NSLog(@"stats: landed after %.2f s, %s", s.call.t < .1f ? s.airT : 0.f, s.call.a.c_str());
    [self feel:p];
    if (_g->mode == M_REPLAY)
        replay::sound(_audio, _g->playback, _g->muted);
    else {
        _audio.snow(s.snow.x, s.snow.y);
        _audio.update(s.phase == READY ? 0 : s.spd, s.air ? 0 : mx(-1, mn(1, _g->body.lean / .92f)), _g->body.brake,
                      s.air, s.air ? mx(0, s.height) : 0, p.landing, p.hit, p.gate, p.finish, (int)_g->mode,
                      _g->muted);
    }
    [self drawHUD];

    Renderer& r = *_r;
    const int dw = (int)v.drawableSize.width, dh = (int)v.drawableSize.height;
    if (dw < 16 || dh < 16)
        return;
    if (dw != _dw || dh != _dh) {
        _dw = dw;
        _dh = dh;
        r.windowChanged();
    }
    _gov.feed(t, r.done.load(), r.turnMs.load());
    if (_stats && t - _statT > 2) {
        NSLog(@"stats: %.1f fps  GPU %.1f ms  tier %d  %dx%d in %dx%d  z %.0f  score %ld  duck %.2f  %.0f km/h  memory %.2f GB",
              _frames / (t - _statT), r.gpuMs.load(), _gov.lvl, r.T.W, r.T.H, dw, dh, s.p.z, s.score,
              s.tuckS, s.spd * 3.6f,
              r.dev.currentAllocatedSize / 1e9);
        _statT = t;
        _frames = 0;
    }
    if (!roomFor(r))
        return;
    int w, h;
    r.setTier(_gov.lvl);
    Renderer::budget(dw, dh, r.ql.scale, w, h);
    if (!r.resize(w, h)) {
        _stage.paused = YES;
        [self notice:@"The GPU is out of memory. Close other apps and reopen Downhill." seconds:60];
        return;
    }
    id<CAMetalDrawable> dr = v.currentDrawable;
    id<MTLCommandBuffer> cb = dr ? [r.queue commandBuffer] : nil;
    if (!cb)
        return;
    _g->render(r, cb, dr.texture, _clean);
    submit(r, cb, dr, nullptr);
    _frames++;
}
@end

// ================================================================ app and scene
@interface SceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@end
@implementation SceneDelegate {
    GameViewController* _game;
}
- (void)scene:(UIScene*)scene
    willConnectToSession:(UISceneSession*)session
                 options:(UISceneConnectionOptions*)options {
    if (![scene isKindOfClass:UIWindowScene.class])
        return;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    self.window.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    _game = [GameViewController new];
    self.window.rootViewController = _game;
    [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene*)scene {
    [_game wake];
}
- (void)sceneWillResignActive:(UIScene*)scene {
    [_game rest];
}
- (void)sceneDidEnterBackground:(UIScene*)scene {
    [_game abandonExport]; // the GPU is off limits from here
}
@end

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation AppDelegate
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(AppDelegate.class));
    }
}
