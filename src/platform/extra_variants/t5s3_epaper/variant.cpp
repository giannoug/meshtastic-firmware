#include "UptimeClock.h"
#include "configuration.h"

#ifdef T5_S3_EPAPER_PRO

#include "Observer.h"
#include "PowerFSM.h"
#include "Wire.h"
#include "buzz.h"
#include "concurrency/OSThread.h"
#include "input/InputBroker.h"
#include "input/TouchScreenImpl1.h"
#include "main.h"
#include "mesh/Default.h"
#include "mesh/Throttle.h"
#include "meshUtils.h"
#include "sleep.h"
#include "touch/TouchDrvGT911.hpp"
#include <atomic>
#include <cstring>

#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
#include "graphics/niche/InkHUD/InkHUD.h"
#include "graphics/niche/InkHUD/Persistence.h"
#include "graphics/niche/InkHUD/SystemApplet.h"
#include "graphics/niche/Utils/FlashData.h"

#include "modules/ExternalNotificationModule.h"

#include "T5Applet.h"
#include "T5AppsApplet.h"
#include "T5MenuApplet.h"
#include "T5MenuTask.h"
#include "T5MessageModel.h"
#include "T5SystemLayer.h"
#ifdef T5_INKHUD_SCREENSHOT
#include "T5Screenshot.h"
#endif

#ifdef T5_INKHUD_TOUCH_CALIBRATION
// Optional touch calibration overlay (-D T5_INKHUD_TOUCH_CALIBRATION): crosshair + coordinates at the last tap.
// Renders only on full re-renders (never clears its fullscreen tile) and skips drawing after a rotation change.
class TouchCalibrationApplet : public NicheGraphics::InkHUD::SystemApplet
{
  public:
    // Nav cell 1-6 as T5Applet hit-tests it, or 0 in the Console mode slot
    static int navCell(int16_t x, uint16_t w, uint16_t h)
    {
        const uint16_t navW = w > h ? w - NicheGraphics::InkHUD::T5Applet::CONSOLE_SLOT_W : w;
        return x < navW ? x * 6 / navW + 1 : 0;
    }

    static void mark(int16_t tx, int16_t ty)
    {
        using namespace NicheGraphics::InkHUD;
        static TouchCalibrationApplet *applet = nullptr;
        auto *inkhud = InkHUD::getInstance();
        if (!applet) {
            applet = new TouchCalibrationApplet;
            applet->name = "TouchCalibration";
            (new Tile)->assignApplet(applet);
            applet->activate();
            applet->bringToForeground();
            inkhud->systemApplets.push_back(applet);
        }
        applet->getTile()->setRegion(0, 0, inkhud->width(), inkhud->height());
        applet->x = tx;
        applet->y = ty;
        applet->markedRotation = inkhud->persistence->settings.rotation;
        LOG_INFO("T5 touch cal: (%d, %d) in %ux%u, nav cell %d/6", tx, ty, inkhud->width(), inkhud->height(),
                 navCell(tx, inkhud->width(), inkhud->height()));
        inkhud->forceUpdate(NicheGraphics::Drivers::EInk::UpdateTypes::FAST, true, true);
    }

    void onRender(bool full) override
    {
        (void)full;
        if (markedRotation != settings->rotation)
            return; // Stale point from the previous rotation's frame
        using NicheGraphics::InkHUD::BLACK;
        drawLine(x - 24, y, x + 24, y, BLACK);
        drawLine(x, y - 24, x, y + 24, BLACK);
        char buf[40];
        snprintf(buf, sizeof(buf), "%d,%d %dx%d c%d", x, y, width(), height(), navCell(x, width(), height()));
        setFont(fontSmall);
        const bool left = x < width() / 2, top = y < height() / 2;
        printAt(left ? x + 30 : x - 30, top ? y + 30 : y - 30, buf, left ? LEFT : RIGHT, top ? TOP : BOTTOM);
    }

  private:
    int16_t x = 0;
    int16_t y = 0;
    uint8_t markedRotation = 0xFF;
};
#endif

// True while a system applet (Menu, Keyboard, App Switcher, a notification...) takes input ahead of user applets
static bool systemAppletOwnsInput()
{
    for (const NicheGraphics::InkHUD::SystemApplet *sa : NicheGraphics::InkHUD::InkHUD::getInstance()->systemApplets) {
        if (sa->handleInput)
            return true;
    }
    return false;
}

// Bridges touch events from TouchScreenImpl1 directly into InkHUD,
// bypassing the InputBroker (which is excluded in InkHUD builds).
// Routing mirrors the mini-epaper-s3 two-way rocker pattern:
//   - Nav left/right: navUp/Down when a system applet has focus (e.g. menu), otherwise ignored
//   - Nav up/down:    navUp/navDown always (menu scroll)
//   - Tap/long-press: direct touch point dispatch (with fallback to short/long button semantics)
class TouchInkHUDBridge : public Observer<const InputEvent *>
{
    int onNotify(const InputEvent *e) override
    {
        auto *inkhud = NicheGraphics::InkHUD::InkHUD::getInstance();

        // Keep alignment in sync with the current rotation so that visual-frame gestures
        // always pass through nav functions without remapping: (rotation + alignment) % 4 == 0.
        inkhud->persistence->settings.joystick.alignment = (4 - inkhud->persistence->settings.rotation) % 4;

        // Check whether a system applet (e.g. menu) is currently handling input
        const bool systemHandlingInput = systemAppletOwnsInput();

        switch (e->inputEvent) {
        case INPUT_BROKER_USER_PRESS:
#ifdef T5_INKHUD_TOUCH_CALIBRATION
            TouchCalibrationApplet::mark(e->touchX, e->touchY);
#endif
            inkhud->touchTap(e->touchX, e->touchY);
            break;
        case INPUT_BROKER_SELECT:
            inkhud->touchLongPress(e->touchX, e->touchY);
            break;
        // Horizontal swipes drive whichever system applet owns input, and nothing else. No T5 screen
        // assigns one, and the stock fallback was applet cycling, which is not user-facing on T5.
        case INPUT_BROKER_LEFT:
            if (systemHandlingInput)
                inkhud->touchNavUp();
            break;
        case INPUT_BROKER_RIGHT:
            if (systemHandlingInput)
                inkhud->touchNavDown();
            break;
        case INPUT_BROKER_UP:
            inkhud->touchNavUp();
            break;
        case INPUT_BROKER_DOWN:
            inkhud->touchNavDown();
            break;
        default:
            break;
        }
        return 0;
    }
};

static TouchInkHUDBridge touchBridge;

T5Mode t5CurrentMode()
{
    return (NicheGraphics::InkHUD::InkHUD::getInstance()->persistence->settings.rotation % 2) ? T5Mode::CARRY : T5Mode::CONSOLE;
}

void t5SetMode(T5Mode mode)
{
    auto *inkhud = NicheGraphics::InkHUD::InkHUD::getInstance();
    uint8_t &rotation = inkhud->persistence->settings.rotation;
    if (rotation == static_cast<uint8_t>(mode))
        return;

    LOG_INFO("T5 mode: rotation %u -> %u", rotation, static_cast<uint8_t>(mode));
    rotation = static_cast<uint8_t>(mode);
    // No joystick.alignment sync needed: TouchInkHUDBridge re-derives it from rotation on every event.
    inkhud->updateLayout(); // Rebuilds tiles, then queues an async FAST redraw
    // The system layer owns its own full-screen tile, which updateLayout does not place: its region and
    // its touch gate both follow the new orientation.
    if (auto *layer = NicheGraphics::InkHUD::T5SystemLayer::getIfBegun())
        layer->onModeChanged();
    // Messaging hands its conversation between the Carry screen and the Console
    // split, and re-places the compose task's own full-screen tile. Draft,
    // destination and layer are applet members, so they ride the re-layout for
    // free (Messaging Final 09).
    NicheGraphics::InkHUD::T5MessageModel::onModeChanged();
    // Apps keeps the open tool and its state across the rotate; only the picker's own full-screen
    // tile has to be re-placed, exactly as the composer's does (Apps 11).
    NicheGraphics::InkHUD::T5AppsApplet::onModeChanged();
    // The menu keeps its section, its selection and any pending picker or confirmation across the
    // rotate; only the page number is recomputed, because every row height changed (Menu Settings 29)
    NicheGraphics::InkHUD::T5MenuApplet::onModeChanged();
    NicheGraphics::InkHUD::T5MenuTask::onModeChanged();
    // Every pixel moved. A blocking FULL merges with that queued FAST
    // (DisplayHealth::prioritize), so the panel does exactly one FULL update and
    // the async render finds nothing left to do.
    inkhud->forceUpdate(NicheGraphics::Drivers::EInk::UpdateTypes::FULL, true, false);
    // InkHUD otherwise only saves settings on clean shutdown / reboot.
    inkhud->persistence->saveSettings();
}

void t5ToggleMode()
{
    t5SetMode(t5CurrentMode() == T5Mode::CARRY ? T5Mode::CONSOLE : T5Mode::CARRY);
}

// The one T5 Home action, shared by the capacitive Home key and a short BOOT press. Temporary system UI
// takes the press through the shared EXIT path and one layer is peeled, an external notification is
// silenced in place, otherwise T5 Home. It never confirms anything, and it never cycles applets.
// Runs inside GT911 polling when the touch key fires, so only asynchronous requests here.
// Callers deliver the user-input power event themselves, before deciding whether to call this at all.
static void t5HomeAction()
{
    using namespace NicheGraphics::InkHUD;
    InkHUD *inkhud = InkHUD::getInstance();
    if (systemAppletOwnsInput()) {
        inkhud->exitShort(); // Menu closes, Keyboard cancels, App Switcher dismisses...
        return;
    }

    playChirp();
    if (moduleConfig.external_notification.enabled && externalNotificationModule->nagging()) {
        externalNotificationModule->stopNow();
        return; // The next press goes Home
    }

    const int8_t home = T5Applet::indexOf("Home");
    if (home >= 0 && inkhud->getActiveApplet() == inkhud->userApplets[home])
        return; // Already there: no refresh
    if (!inkhud->showApplet(home, NicheGraphics::Drivers::EInk::UpdateTypes::UNSPECIFIED, true))
        inkhud->openAppSwitcher(); // Defensive: Home unavailable, still a way out
}

// Capacitive Home key
static void t5HomeKey()
{
    powerFSM.trigger(EVENT_INPUT);
    if (T5UiGate::claimWake())
        return; // This press only woke the display
    t5HomeAction();
}

void t5BootShortPress()
{
    // TwoButton has already delivered EVENT_PRESS, at button-down
    if (T5UiGate::claimWake())
        return; // This press only woke the display
    t5HomeAction();
}

void t5BootLongPress()
{
    // No production UI action, by design. TwoButton's EVENT_PRESS has already counted the press as user
    // activity, so the display still wakes and the screen timer still restarts; claim that wake so it is
    // not left for a later press to consume.
    (void)T5UiGate::claimWake();
}
#endif // MESHTASTIC_INCLUDE_NICHE_GRAPHICS

TouchDrvGT911 touch;

namespace
{
constexpr uint8_t BACKLIGHT_ON_LEVEL = HIGH;
constexpr uint8_t BACKLIGHT_OFF_LEVEL = LOW;
volatile bool backlightUserEnabled = true;
volatile bool backlightForcedByTimeout = false;
volatile bool backlightForcedBySleep = false;

void applyBacklightState()
{
    const bool shouldOn = backlightUserEnabled && !backlightForcedByTimeout && !backlightForcedBySleep;
    digitalWrite(BOARD_BL_EN, shouldOn ? BACKLIGHT_ON_LEVEL : BACKLIGHT_OFF_LEVEL);
}

volatile bool touchInputEnabled = true;
volatile bool touchForcedByTimeout = false;
volatile bool touchControllerReady = false;
volatile bool touchLightSleepActive = false;
volatile bool touchNeedsWake = false;
volatile bool touchIndicatorRefreshPending = false;
// The timeout gate skips GT911 reads, so the controller can still hold a touch or Home report from then
volatile bool touchDrainPending = false;
// Whether a finger is on the panel right now, and when the current contact began. A system surface that
// appears under a finger already down must not activate from that contact (System UI G1, G2), and a tap
// arrives at release, so the gate needs the start of the sequence, not the moment of the tap.
volatile bool touchIsDown = false;
volatile uint32_t touchDownAtMs = 0;
// When the light-sleep resume happened, not when the block expires: an interval bounds a missed
// 0-check by the settle time, where a stored deadline would block for up to half a wrap cycle.
constexpr uint32_t TOUCH_RESUME_BLOCK_MS = 150;
volatile uint32_t touchResumeAtMs = 0;
// Set each time the timeout gate is released, i.e. once per actual wake. Claimed by the input path
// which caused that wake, so the waking press is consumed instead of also acting. Written from the
// PowerFSM action and read from the side-key thread and the BOOT input path, so a real atomic: the
// claim has to be one indivisible test-and-clear, and ++ on a volatile is not a read-modify-write.
std::atomic<bool> wakeUnclaimed{false};
volatile bool homeCapButtonEventsEnabled = false;
#if HAS_SCREEN
uint32_t lastTouchIndicatorMs = 0;
#endif

void showTouchIndicator(const char *text)
{
#if HAS_SCREEN
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
    // InkHUD builds render a dedicated bottom-edge "TOUCH OFF" overlay instead of popup banners.
    (void)text;
    return;
#else
    // Keep repeated notifications low profile and non-spammy.
    if ((millis() - lastTouchIndicatorMs) < 500) {
        return;
    }
    lastTouchIndicatorMs = millis();
    if (screen) {
        screen->showSimpleBanner(text, 1400);
    }
#endif
#else
    (void)text;
#endif
}

#if defined(BOARD_PCA9535_ADDR) && defined(BOARD_PCA9535_BUTTON_MASK)
bool readPca9535Port1(uint8_t *value)
{
    if (!value) {
        return false;
    }

    Wire.beginTransmission(BOARD_PCA9535_ADDR);
    Wire.write((uint8_t)0x01); // input port 1
    if (Wire.endTransmission(false) != 0) {
        return false;
    }
    if (Wire.requestFrom((uint8_t)BOARD_PCA9535_ADDR, (uint8_t)1) != 1) {
        return false;
    }

    *value = Wire.read();
    return true;
}

bool isPca9535SideKeyPressed()
{
    uint8_t port1 = 0xFF;
    if (!readPca9535Port1(&port1)) {
        return false;
    }

    return (port1 & BOARD_PCA9535_BUTTON_MASK) == 0;
}

class SideKeyInterruptThread : public concurrency::OSThread
{
  public:
    SideKeyInterruptThread() : concurrency::OSThread("t5s3SideKeyInt", SAMPLE_MS)
    {
        // Do not run unless an edge arrives.
        OSThread::disable();
        instance = this;
#ifdef ARCH_ESP32
        lsObserver.observe(&notifyLightSleep);
        lsEndObserver.observe(&notifyLightSleepEnd);
#endif
    }

    void begin()
    {
        pinMode(BOARD_PCA9535_INT, INPUT_PULLUP);
        attachInterrupt(BOARD_PCA9535_INT, SideKeyInterruptThread::isr, FALLING);
    }

  protected:
    int32_t runOnce() override
    {
        const uint32_t now = millis();

        // 0 means the device has never light-slept, so no block is armed - test it first.
        if (touchResumeAtMs != 0 && Throttle::isWithinTimespanMs(touchResumeAtMs, TOUCH_RESUME_BLOCK_MS)) {
            resetStateAndStop();
            return OSThread::disable();
        }

        if (touchLightSleepActive) {
            resetStateAndStop();
            return OSThread::disable();
        }

        // Ignore side-key handling while BOOT/user button is held.
        if (digitalRead(BUTTON_PIN) == LOW) {
#if defined(MESHTASTIC_INCLUDE_INKHUD) && defined(T5_INKHUD_SCREENSHOT)
            // Screenshot chord: debounced side-key press while BOOT is held, before the side long-press
            if (state == State::IRQ_PENDING && (uint32_t)(now - irqAtMs) < DEBOUNCE_MS)
                return SAMPLE_MS;
            if (!longPressFired && isPca9535SideKeyPressed())
                T5Screenshot::chord();
#endif
            resetStateAndStop();
            return OSThread::disable();
        }

        switch (state) {
        case State::IRQ_PENDING:
            // Initial debounce after expander interrupt edge.
            if ((uint32_t)(now - irqAtMs) < DEBOUNCE_MS) {
                return SAMPLE_MS;
            }

            if (isPca9535SideKeyPressed()) {
                state = State::PRESSED;
                pressStartMs = now;
                return SAMPLE_MS;
            }

            // Spurious/cleared edge.
            resetStateAndStop();
            return OSThread::disable();

        case State::PRESSED: {
            if (isPca9535SideKeyPressed()) {
                // Fire long-press action as soon as threshold is reached, without waiting for release.
                if (!longPressFired && (uint32_t)(now - pressStartMs) >= LONG_PRESS_MIN_MS &&
                    (uint32_t)(now - lastActionMs) >= ACTION_COOLDOWN_MS) {
                    powerFSM.trigger(EVENT_PRESS); // User activity, like the short press
                    // A long press always toggles the light, waking or not; claim so the wake is not
                    // left for an unrelated later press to consume
                    (void)T5UiGate::claimWake();
                    t5BacklightToggleUser();
                    longPressFired = true;
                    lastActionMs = now;
                }
                return SAMPLE_MS;
            }

            // Released: if long-press already fired, do nothing. Otherwise classify short press.
            const uint32_t heldMs = now - pressStartMs;
            if (!longPressFired && heldMs >= SHORT_PRESS_MIN_MS && (uint32_t)(now - lastActionMs) >= ACTION_COOLDOWN_MS) {
                // A press which woke the display only wakes. Without the event PowerFSM stays DARK and
                // re-applies the gate on its next pass, so the event goes first and the wake is claimed after.
                powerFSM.trigger(EVENT_PRESS);
                if (!T5UiGate::claimWake()) {
                    toggleTouchInputEnabled();
                }
                lastActionMs = now;
            }

            resetStateAndStop();
            return OSThread::disable();
        }

        case State::REST:
        default:
            return OSThread::disable();
        }
    }

  private:
    enum class State : uint8_t {
        REST,
        IRQ_PENDING,
        PRESSED,
    };

    static constexpr uint32_t SAMPLE_MS = 15;
    static constexpr uint32_t DEBOUNCE_MS = 25;
    static constexpr uint32_t SHORT_PRESS_MIN_MS = 30;
    static constexpr uint32_t LONG_PRESS_MIN_MS = 450;
    static constexpr uint32_t ACTION_COOLDOWN_MS = 180;

    static SideKeyInterruptThread *instance;

    static void isr()
    {
        if (instance) {
            instance->onInterruptEdge();
        }
    }

    void onInterruptEdge()
    {
        if (touchLightSleepActive) {
            return;
        }
        // See the runOnce() guard above for why 0 must be tested separately.
        if (touchResumeAtMs != 0 && Throttle::isWithinTimespanMs(touchResumeAtMs, TOUCH_RESUME_BLOCK_MS)) {
            return;
        }
        if (state != State::REST) {
            return;
        }

        state = State::IRQ_PENDING;
        irqAtMs = millis();
        startThread();
    }

    void startThread()
    {
        if (!OSThread::enabled) {
            OSThread::setIntervalFromNow(0);
            OSThread::enabled = true;
            runASAP = true;
        }
    }

    void resetStateAndStop()
    {
        state = State::REST;
        longPressFired = false;
        if (OSThread::enabled) {
            OSThread::disable();
        }
    }

#ifdef ARCH_ESP32
    int onLightSleep(void *)
    {
        detachInterrupt(BOARD_PCA9535_INT);
        // Clear any latched PCA9535 interrupt before enabling GPIO wake.
        // If INT is left asserted low, light sleep exits immediately.
        uint8_t ignored = 0xFF;
        (void)readPca9535Port1(&ignored);
        resetStateAndStop();
        return 0;
    }

    int onLightSleepEnd(esp_sleep_wakeup_cause_t cause)
    {
        (void)cause;
        // Consume any pending interrupt source before reattaching ISR.
        uint8_t ignored = 0xFF;
        (void)readPca9535Port1(&ignored);
        pinMode(BOARD_PCA9535_INT, INPUT_PULLUP);
        attachInterrupt(BOARD_PCA9535_INT, SideKeyInterruptThread::isr, FALLING);

        return 0;
    }

    CallbackObserver<SideKeyInterruptThread, void *> lsObserver{this, &SideKeyInterruptThread::onLightSleep};
    CallbackObserver<SideKeyInterruptThread, esp_sleep_wakeup_cause_t> lsEndObserver{this,
                                                                                     &SideKeyInterruptThread::onLightSleepEnd};
#endif

    volatile State state = State::REST;
    volatile uint32_t irqAtMs = 0;
    uint32_t pressStartMs = 0;
    bool longPressFired = false;
    uint32_t lastActionMs = 0;
};

SideKeyInterruptThread *SideKeyInterruptThread::instance = nullptr;
SideKeyInterruptThread *sideKeyThread = nullptr;
#endif

#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
// The band lives in the nav slot, so a change to it is a change to the frame.
// Timeout keeps the explicit FAST that TouchStatus has always used; wake asks for UNSPECIFIED so that
// DisplayHealth gets to promote the reconciling full-frame render to FULL.
// One redraw for a lock-band change. The band itself is owned by T5SystemLayer, which has already been
// told what changed; this only asks for the frame that shows it.
//
// Entering the timeout adds the band in the FAST refresh the shared TOUCH OFF strip used to consume, so
// it costs nothing extra. Waking asks for an ordinary update instead, and renders everything: while the
// gate was set the Renderer held the snapshot, so this one frame is the whole logical UI, rebuilt from
// live state, with DisplayHealth free to promote it to FULL.
void refreshTouchIndicatorInInkHUD(
    NicheGraphics::Drivers::EInk::UpdateTypes type = NicheGraphics::Drivers::EInk::UpdateTypes::FAST, bool async = true)
{
    NicheGraphics::InkHUD::InkHUD::getInstance()->forceUpdate(type, true, async);
}
#endif

} // namespace

// The front light survives a reboot, as the frozen DISPLAY page promises (Menu Settings 05,
// decision 2). InkHUD's own settings are written only on a clean shutdown, so this preference has
// its own small store - under the key and layout the shared menu already used for it, so a stored
// value still reads. FlashData is a NicheGraphics tool and does not exist on a build without it;
// such a build has no DISPLAY page to set the preference from either, so there the light keeps its
// compiled-in default.
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
namespace
{
constexpr uint32_t T5_BACKLIGHT_PREFS_VERSION = 1;

struct T5BacklightPrefs {
    uint32_t version = T5_BACKLIGHT_PREFS_VERSION;
    bool keepOn = true;
};

T5BacklightPrefs backlightPrefs;
bool backlightPrefsLoaded = false;
} // namespace

bool t5BacklightLoadPreference()
{
    if (!backlightPrefsLoaded) {
        T5BacklightPrefs loaded;
        if (NicheGraphics::FlashData<T5BacklightPrefs>::load(&loaded, "t5_backlight") &&
            loaded.version == T5_BACKLIGHT_PREFS_VERSION)
            backlightPrefs = loaded;
        backlightPrefsLoaded = true;
    }
    return backlightPrefs.keepOn;
}

static void t5BacklightStorePreference(bool enabled)
{
    t5BacklightLoadPreference();
    backlightPrefs.version = T5_BACKLIGHT_PREFS_VERSION;
    backlightPrefs.keepOn = enabled;
    NicheGraphics::FlashData<T5BacklightPrefs>::save(&backlightPrefs, "t5_backlight");
}
#else
bool t5BacklightLoadPreference()
{
    return true;
}
static void t5BacklightStorePreference(bool) {}
#endif

void t5BacklightSetUserEnabled(bool enabled)
{
    const bool changed = backlightUserEnabled != enabled;
    backlightUserEnabled = enabled;
    if (enabled) {
        // Manual ON should release auto-off gates.
        backlightForcedByTimeout = false;
        backlightForcedBySleep = false;
    }
    applyBacklightState();

    // Written once per real change, never on a render or a tick
    if (changed)
        t5BacklightStorePreference(enabled);
}

bool t5BacklightIsUserEnabled()
{
    return backlightUserEnabled;
}

void t5BacklightToggleUser()
{
    t5BacklightSetUserEnabled(!backlightUserEnabled);
}

void t5BacklightSetForcedByTimeout(bool forced)
{
    backlightForcedByTimeout = forced;
    applyBacklightState();
}

void t5BacklightSetForcedBySleep(bool forced)
{
    backlightForcedBySleep = forced;
    applyBacklightState();
}

void t5TouchSetForcedByTimeout(bool forced)
{
#ifdef MESHTASTIC_INCLUDE_INKHUD
    NicheGraphics::InkHUD::InkHUD::getInstance()->setTouchTimedOut(forced);
#endif
    if (touchForcedByTimeout == forced) {
        return;
    }

    touchForcedByTimeout = forced;
    touchIndicatorRefreshPending = true;

#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
    // The band, the ASLEEP stamp and the wake reconcile all live in the system layer. Reconciling before
    // the redraw below is what makes the wake a single correct frame rather than the stale snapshot
    // followed by a second update.
    if (auto *layer = NicheGraphics::InkHUD::T5SystemLayer::getIfBegun()) {
        if (forced)
            layer->onTimeoutGateSet();
        else
            layer->onTimeoutGateClear();
    }
#endif
    if (!forced) {
        touchDrainPending = true;
        wakeUnclaimed = true; // A wake, for the press that caused it to claim
    }

    if (forced) {
        // Timeout only gates touch input in software. Avoid GT911 I2C here because
        // PowerFSM same-state transitions can fire from phone contact and screen timeout.
        touchNeedsWake = false;
    } else if (touchInputEnabled && touchControllerReady && !touchLightSleepActive) {
        touchNeedsWake = false;
    }

#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
    if (!touchLightSleepActive) {
        // Waking reconciles the snapshot with live state: one complete logical frame, requested as an
        // ordinary update so DisplayHealth chooses the waveform. Never an explicit FAST, which would
        // bypass promotion. Entering the timeout only adds the band, in TouchStatus' usual FAST budget.
        refreshTouchIndicatorInInkHUD(forced ? NicheGraphics::Drivers::EInk::UpdateTypes::FAST
                                             : NicheGraphics::Drivers::EInk::UpdateTypes::UNSPECIFIED);
        touchIndicatorRefreshPending = false;
    }
#endif
}

bool t5TouchIsForcedByTimeout()
{
    return touchForcedByTimeout;
}

// ------------------------------------------------------------------ screen timeout
//
// The one canonical source for when the display times out. See variant.h for why PowerFSM's timed
// transition could not be it, and what re-arms this one.

namespace
{
// Absolute deadline, or 0 when nothing is armed. timerEndsAtMillis() never returns 0, so the
// sentinel can never collide with a real deadline (Throttle.h)
uint32_t screenTimeoutAtMs = 0;
} // namespace

bool t5ScreenTimeoutDisabled()
{
    return config.display.screen_on_secs == 0;
}

void t5ScreenTimeoutArm()
{
    if (t5ScreenTimeoutDisabled()) {
        screenTimeoutAtMs = 0; // Nothing is counting, so nothing can expire
        return;
    }
    screenTimeoutAtMs =
        Time::timerEndsAtMillis(Default::getConfiguredOrDefaultMs(config.display.screen_on_secs, default_screen_on_secs));
}

// Changing the setting re-arms from now, so raising or lowering it is never also an immediate sleep:
// the tap that changed it is the most recent thing the user did
void t5ScreenTimeoutApply()
{
    t5ScreenTimeoutArm();
}

bool t5ScreenTimeoutExpired()
{
    return screenTimeoutAtMs != 0 && Throttle::deadlinePassed(screenTimeoutAtMs);
}

namespace T5UiGate
{
bool snapshotHeld()
{
    return touchForcedByTimeout;
}

void enterTimeout()
{
    t5BacklightSetForcedByTimeout(true);
    t5TouchSetForcedByTimeout(true);
}

// Mirror of enterTimeout(): the user's own backlight and touch settings stay as they are
void userWake()
{
    t5BacklightSetForcedByTimeout(false);
    t5TouchSetForcedByTimeout(false);
}

bool claimWake()
{
    return wakeUnclaimed.exchange(false);
}
} // namespace T5UiGate

void t5SetHomeCapButtonEventsEnabled(bool enabled)
{
    homeCapButtonEventsEnabled = enabled;
}

bool isTouchInputEnabled()
{
    return touchInputEnabled && !touchForcedByTimeout && !touchLightSleepActive;
}

// The user's own preference alone, with neither gate folded in. The lock band has to tell a choice apart
// from a sleeping screen, and the combined boolean above cannot (Lock and Power 01).
bool t5TouchPreferenceEnabled()
{
    return touchInputEnabled;
}

void setTouchInputEnabled(bool enabled, bool showIndicator)
{
    if (touchInputEnabled == enabled) {
        LOG_DEBUG("touchscreen1: setTouchInputEnabled no-op en=%d", enabled);
        return;
    }

    LOG_DEBUG("touchscreen1: setTouchInputEnabled %d -> %d (showIndicator=%d)", touchInputEnabled, enabled, showIndicator);
    touchInputEnabled = enabled;

    if (enabled) {
        touchNeedsWake = touchControllerReady;
        if (touchControllerReady && !touchLightSleepActive) {
            LOG_DEBUG("touchscreen1: wakeup() on enable");
            touch.wakeup();
            touchNeedsWake = false;
        }
    } else {
        touchNeedsWake = false;
        if (touchControllerReady && !touchLightSleepActive) {
            LOG_DEBUG("touchscreen1: sleep() on disable");
            touch.sleep();
        }
        if (showIndicator) {
            showTouchIndicator("Touch OFF");
            touchIndicatorRefreshPending = true;
        }
    }

#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
    // Manual TOUCH OFF is not a snapshot: the app keeps rendering live under the band, and there is no
    // stamp. The band simply follows the preference.
    if (auto *layer = NicheGraphics::InkHUD::T5SystemLayer::getIfBegun())
        layer->onTouchPreferenceChanged();

    if (showIndicator && !touchLightSleepActive) {
        refreshTouchIndicatorInInkHUD();
        touchIndicatorRefreshPending = false;
    }
#endif
}

void toggleTouchInputEnabled()
{
    setTouchInputEnabled(!touchInputEnabled, true);
}

// Commands the GT911 into standby before the Wire bus is torn down.
// notifyDeepSleep fires before Wire.end() in doDeepSleep(), so I2C is still available here.
struct TouchDeepSleepObserver {
    int onDeepSleep(void *)
    {
        touch.sleep();
        return 0;
    }
    CallbackObserver<TouchDeepSleepObserver, void *> observer{this, &TouchDeepSleepObserver::onDeepSleep};
} static touchDeepSleepObserver;

#ifdef ARCH_ESP32
struct TouchLightSleepObserver {
    int onLightSleep(void *)
    {
        // No render here. Light sleep is only ever reached from the timeout gate, so the band is already
        // on the panel and the image below it is a snapshot; entering sleep changes neither.
        // InkHUD::Events::beforeLightSleep still waits out any update already in flight.
        touchLightSleepActive = true;
        return 0;
    }

    CallbackObserver<TouchLightSleepObserver, void *> observer{this, &TouchLightSleepObserver::onLightSleep};
} static touchLightSleepObserver;

struct TouchLightSleepEndObserver {
    int onLightSleepEnd(esp_sleep_wakeup_cause_t cause)
    {
        (void)cause;
        touchLightSleepActive = false;

        if (!touchControllerReady) {
            return 0;
        }

        if (touchInputEnabled && !touchForcedByTimeout) {
            touchNeedsWake = true;
        } else {
            touchNeedsWake = false;
        }

        touchResumeAtMs = Time::skipZero(Time::getMillis());
        // No render here either. Leaving light sleep is not a wake: the timeout gate is still set and
        // the band still reads ASLEEP, so there is nothing new to draw.
        return 0;
    }

    CallbackObserver<TouchLightSleepEndObserver, esp_sleep_wakeup_cause_t> observer{this,
                                                                                    &TouchLightSleepEndObserver::onLightSleepEnd};
} static touchLightSleepEndObserver;
#endif

bool readTouch(int16_t *x, int16_t *y)
{
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
    constexpr uint32_t TOUCH_WAKE_SUPPRESS_MS = 60;
    static uint32_t suppressFromMs = 0; // 0 = not suppressing, same reading as touchResumeAtMs
    static bool seenTouchEnabled = false;

    // Reset transient gesture helpers whenever touch mode changes.
    if (const bool enabled = isTouchInputEnabled(); seenTouchEnabled != enabled) {
        seenTouchEnabled = enabled;
        suppressFromMs = 0;
    }

    // Let buses and peripherals settle briefly after light-sleep wake. 0 means no wake yet.
    if (touchResumeAtMs != 0 && Throttle::isWithinTimespanMs(touchResumeAtMs, TOUCH_RESUME_BLOCK_MS)) {
        return false;
    }

    if (touchIndicatorRefreshPending) {
        refreshTouchIndicatorInInkHUD();
        touchIndicatorRefreshPending = false;
    }

    if (!isTouchInputEnabled()) {
        return false;
    }

    if (touchNeedsWake && touchControllerReady) {
        LOG_DEBUG("touchscreen1: wakeup() on deferred resume");
        touch.wakeup();
        touchNeedsWake = false;
        suppressFromMs = Time::skipZero(Time::getMillis());
        return false;
    }

    // After a recovery pulse, emit a brief "released" window so gesture state can reset.
    if (suppressFromMs != 0 && Throttle::isWithinTimespanMs(suppressFromMs, TOUCH_WAKE_SUPPRESS_MS)) {
        return false;
    }

    // One read discards the stale report; mask Home so a press latched in the dark doesn't fire now.
    if (touchDrainPending) {
        touchDrainPending = false;
        const bool homeEnabled = homeCapButtonEventsEnabled;
        homeCapButtonEventsEnabled = false;
        touch.getTouchPoints();
        homeCapButtonEventsEnabled = homeEnabled;
        return false;
    }
#endif

    if (!digitalRead(GT911_PIN_INT)) {
        // 0.4.x deprecates getPoint() in favour of getTouchPoints(); only the first touch is used here.
        const TouchPoints &points = touch.getTouchPoints();
        if (points.getPointCount()) {
            const int16_t raw_x = static_cast<int16_t>(points.getPoint(0).x);
            const int16_t raw_y = static_cast<int16_t>(points.getPoint(0).y);
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
            auto *inkhud = NicheGraphics::InkHUD::InkHUD::getInstance();
            // Transform raw GT911 axes to visual-frame coordinates for the current display rotation.
            // rotation=3 is the physical identity (device's default orientation).
            switch (inkhud->persistence->settings.rotation) {
            default:
            case 3:
                *x = raw_x;
                *y = raw_y;
                break; // identity
            case 2:
                *x = (EPD_WIDTH - 1) - raw_y;
                *y = raw_x;
                break; // 90° CW tilt
            case 1:
                *x = (EPD_HEIGHT - 1) - raw_x;
                *y = (EPD_WIDTH - 1) - raw_y;
                break; // 180° flip
            case 0:
                *x = raw_y;
                *y = (EPD_HEIGHT - 1) - raw_x;
                break; // 90° CCW tilt
            }
            // The above is the full 960x540 panel, but InkHUD draws into ED047TC1's 928x508 safe area, placed at
            // physical (+16,+16) with 16 px margins on all four sides. Equal margins make the safe-area origin
            // (16,16) in every rotation's visual frame, so one translation covers all rotations.
            constexpr int16_t SAFE_AREA_INSET = 16;
            if (*x < SAFE_AREA_INSET || *x >= SAFE_AREA_INSET + inkhud->width() || *y < SAFE_AREA_INSET ||
                *y >= SAFE_AREA_INSET + inkhud->height())
                return false; // In the margin: no InkHUD control there
            *x -= SAFE_AREA_INSET;
            *y -= SAFE_AREA_INSET;
#else
            *x = raw_x;
            *y = raw_y;
#endif
            if (!touchIsDown) {
                touchIsDown = true;
                touchDownAtMs = Time::stampMillis();
            }
            LOG_INPUT("touched(%d/%d)", *x, *y);
            return true;
        }
    }

    touchIsDown = false; // Contact ended (or never started). touchDownAtMs keeps the last start.
    return false;
}

bool t5TouchIsDown()
{
    return touchIsDown;
}

uint32_t t5TouchDownAtMs()
{
    return touchDownAtMs;
}

void variant_shutdown()
{
    // Ensure backlight is off during deep sleep.
    t5BacklightSetForcedBySleep(true);
}

void lateInitVariant()
{
    touch.setPins(GT911_PIN_RST, GT911_PIN_INT);
    if (touch.begin(Wire, GT911_SLAVE_ADDRESS_H, GT911_PIN_SDA, GT911_PIN_SCL)) {
        // Match LilyGO sample behavior: GT911 center/home capacitive key callback.
        touch.setHomeButtonCallback(
            [](void *user_data) {
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
                if (!homeCapButtonEventsEnabled) {
                    return;
                }

                static uint32_t lastHomeMs = 0;
                const uint32_t now = millis();
                if ((uint32_t)(now - lastHomeMs) < 220) {
                    return; // debounce repeated key reports while still touched
                }
                lastHomeMs = now;

                t5HomeKey();
#else
                (void)user_data;
#endif
            },
            nullptr);
        touchControllerReady = true;
        touchInputEnabled = true;
        touchForcedByTimeout = false;
        touchLightSleepActive = false;
        touchDeepSleepObserver.observer.observe(&notifyDeepSleep);
#ifdef ARCH_ESP32
        touchLightSleepObserver.observer.observe(&notifyLightSleep);
        touchLightSleepEndObserver.observer.observe(&notifyLightSleepEnd);
#endif
        touchScreenImpl1 = new TouchScreenImpl1(EPD_WIDTH, EPD_HEIGHT, readTouch);
        touchScreenImpl1->init();
#ifdef MESHTASTIC_INCLUDE_NICHE_GRAPHICS
        touchBridge.observe(touchScreenImpl1);
#endif
    } else {
        touchControllerReady = false;
        LOG_ERROR("Failed to find touch controller");
    }

#if defined(BOARD_PCA9535_ADDR) && defined(BOARD_PCA9535_BUTTON_MASK)
    // Start side-key interrupt handling after touch init is complete.
    if (!sideKeyThread) {
        sideKeyThread = new SideKeyInterruptThread();
        sideKeyThread->begin();
    }
#endif
}
#endif
