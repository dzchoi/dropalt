-- Core key mapping engine for the "keymap" module

-- Only the `base` and `package` modules are preloaded and registered in the global
-- environment. We don't need to explicitly "require" the `fw` module.
-- fw = require "fw"



-- Manually assign a non-nil value to package.loaded["keymap"], so require("keymap")
-- returns this value. Necessary because the firmware uses a simplified require() that
-- does not automatically fill package.loaded[].
package.loaded[...] = true  -- Vararg (...) here receives a single argument, "keymap".



-------- Configuration
-- TAPPING_TERM_MS defines the maximum interval between press and release for a key input
-- to be recognized as a tap. TapHold defaults to this value; TapDance and TapSeq
-- default to 2 ms less so an outer dance finishes before a nested TapHold.
TAPPING_TERM_MS = 200



-------- Lightweight class implementation with single inheritance
function Class(parent)
    -- Instances look up methods in their class; classes look up inherited members in
    -- their single parent.
    local cls = setmetatable({}, {
        -- Setup inheritance through __index.
        __index = parent,

        -- Use the nearest init() in the inheritance chain. An overriding initializer
        -- must explicitly call its parent's init() when parent state is needed.
        __call = function(self, ...)
            local obj = setmetatable({}, self)
            local init = self.init
            if init then
                init(obj, ...)
            end
            return obj
        end
    })
    cls.__index = cls

    -- Custom metamethods must be defined on each class that uses them.
    -- Example: A = Class(); function A:__eq(other) ... end
    return cls
end

-------- Base
-- Base class for all keymaps.
Base = Class()

-- Class variables
Base.c_keymap_table = {}       -- Global table that holds slot-keymap associations.
Base.c_current_slot_index = 0  -- Index of the slot currently under processing.

-- Convert shorthand keymap values to keymap instances.
function Base.to_keymap(map)
    if type(map) == "string" then
        return Lit(map)
    elseif type(map) == "function" then
        return Function(map)
    end
    return map
end

function Base:init()
    -- Initialize the new instance (`self`).
    self.m_press_count = 0
end

-- The base class provides virtual methods for processing press and release events, but
-- does not trigger keys actually.
function Base:on_press() end
function Base:on_release() end

function Base:_press()
    self.m_press_count = self.m_press_count + 1
    if self.m_press_count == 1 then
        self:on_press()
    end
end

function Base:_release()
    self.m_press_count = self.m_press_count - 1
    if self.m_press_count == 0 then
        self:on_release()
    end
end

function Base:is_pressed()
    return self.m_press_count > 0
end

-------- Lit
-- Lit(keyname) creates a keymap instance that triggers press/release events for the
-- given key. Refer to hid_keycodes.hpp for valid key names.
-- Calls with the same keyname returns the same instance instead of a new instance.
Lit = Class(Base)

function Lit:init(keyname)
    Base.init(self)
    self.m_keycode = fw.keycode(keyname)
end

-- Replace Lit's constructor with a memoized version.
local lit_cache = {}
local lit_metatable = getmetatable(Lit)
local lit_old_ctor = lit_metatable.__call
lit_metatable.__call = function(self, keyname)
    local obj = lit_cache[keyname]
    if not obj then
        obj = lit_old_ctor(self, keyname)
        lit_cache[keyname] = obj
    end
    return obj
end

function Lit:on_press()
    fw.send_key(self.m_keycode, true)
end

function Lit:on_release()
    fw.send_key(self.m_keycode, false)
end

-------- Function
-- Function(func1 [, func2]) creates a keymap instance that calls func1() on press and
-- optionally func2() on release.
Function = Class(Base)

function Function:init(func1, func2)
    Base.init(self)
    self.m_func1 = func1
    self.m_func2 = func2
end

function Function:on_press()
    self.m_func1()
end

function Function:on_release()
    if self.m_func2 then
        self.m_func2()
    end
end

-------- OneShot
-- OneShot(keymap) forces the given keymap to trigger as a quick tap, ignoring holds.
OneShot = Class(Base)

function OneShot:init(map)
    Base.init(self)
    self.m_map = self.to_keymap(map)
end

function OneShot:on_press()
    self.m_map:_press()
    self.m_map:_release()
end

-------- Predicate
-- Predicate(pred) calls pred() when Predicate:is_pressed() is invoked.
Predicate = Class()

function Predicate:init(pred)
    self.m_pred = pred
end

function Predicate:is_pressed()
    return self.m_pred()
end

-------- If
-- If(condition, map_true, map_false) acts as map_true when condition:is_pressed()
-- returns true, or as map_false otherwise. A function condition is automatically
-- wrapped in Predicate.
If = Class(Base)

function If:init(condition, map_true, map_false)
    Base.init(self)
    if type(condition) == "function" then
        condition = Predicate(condition)
    end
    self.m_condition = condition
    self.m_map_true = self.to_keymap(map_true)
    self.m_map_false = self.to_keymap(map_false)
    self.m_map_chosen = false
end

function If:on_press()
    assert( self.m_map_chosen == false )
    if self.m_condition:is_pressed() then
        self.m_map_chosen = self.m_map_true
    else
        self.m_map_chosen = self.m_map_false
    end
    self.m_map_chosen:_press()
end

function If:on_release()
    self.m_map_chosen:_release()
    self.m_map_chosen = false
end

-------- Without
-- Without(modifier, keymap) temporarily releases a pressed modifier while keymap runs,
-- then restores it. If the modifier is not pressed, the release/restore pair is a no-op.
Without = Class(Base)

function Without:init(modifier, map)
    Base.init(self)
    self.m_modifier = self.to_keymap(modifier)
    self.m_map = self.to_keymap(map)
end

function Without:on_press()
    self.m_modifier:_release()
    self.m_map:_press()
end

function Without:on_release()
    self.m_map:_release()
    -- Base.m_press_count is signed, so this balances the release above without
    -- pressing the modifier if it was not pressed initially or was released externally.
    self.m_modifier:_press()
end

-------- Deferrable
-- [Defer mode]
-- When active, defer mode causes all key events, except those targeting the "deferrer"
-- (the keymap that started defer mode), to be deferred instead of processed immediately.
-- Deferred events are processed once defer mode is stopped. This mechanism is useful
-- for keymaps whose behavior depends on a later condition. For example, TapHold uses
-- defer mode to trigger a normal SPACE key when SPACE is tapped, or RSHFT when SPACE is
-- held.
--
-- During defer mode, events for the deferrer's slot are dispatched immediately through
-- that slot's keymap _press()/_release(), including any wrappers around the deferrer.
-- Events for other slots notify the chain through on_other_press()/on_other_release()
-- and remain queued unless a handler returns a truthy value to dispatch them immediately.
--
-- When defer mode ends, all queued events are revisited as if they have just arrived.
-- Each event is dispatched through its slot's keymap _press()/_release().
--
-- [Multiple deferrers]
-- If the deferrer keymap is defined with nested keymaps, those nested keymaps can also
-- start defer mode, potentially in overlapping fashion. All keymaps that start defer
-- mode are linked into a chain (called the "deferrer chain" or "deferrers"), starting
-- from the outermost keymap (known as the "defer owner" or simply "deferrer"). Defer
-- mode remains active until all deferrers in the chain have stopped defer mode.
--
-- Note: All keymaps in a chain share a single slot (Deferrable.c_slot_index), fixed to the
-- slot of the outermost deferrer. A nested deferrer extends the chain via start_defer(),
-- which reads Base.c_current_slot_index, so that value must equal the chain's slot
-- whenever a nested deferrer starts. See TapHold:help_decide() for how this is upheld
-- when a deferrer is started from a tap/hold decision.
--
-- When a deferred event triggers the deferrer's on_other_press/release() methods, each
-- deferrer's on_other_press/release() is invoked in order from outermost to innermost.
--
-- When a deferrer exits defer mode by calling stop_defer(), it is removed from the
-- deferrer chain. An in-progress notification still uses its original chain snapshot;
-- later events no longer notify the removed deferrer. Once the chain is empty, queued
-- events are dispatched normally through their slot keymaps.

Deferrable = Class(Base)

-- Shared chain state belongs to Deferrable, including when accessed by subclasses.
Deferrable.c_owner = false    -- Defer owner is the head of the deferrer chain.
Deferrable.c_slot_index = 0   -- Key slot index (common to all deferrers)
Deferrable.remove_last = fw.defer_remove_last  -- Deferrable.remove_last(): void

function Deferrable:init()
    Base.init(self)
    self.m_next = false  -- Link to the next deferrer
end

function Deferrable:on_other_press() end
function Deferrable:on_other_release() end

function Deferrable:start_defer()  -- Start defer mode.
    fw.log("Map: start defer")
    self.m_next = false

    if not Deferrable.c_owner then
        Deferrable.c_owner = self
        Deferrable.c_slot_index = Base.c_current_slot_index
        fw.defer_start()
        return
    end

    assert( Deferrable.c_slot_index == Base.c_current_slot_index,
        "defer not stopped correctly?" )
    local deferrer = Deferrable.c_owner
    while deferrer.m_next do
        deferrer = deferrer.m_next
    end
    deferrer.m_next = self
end

-- Any deferrer in the chain can stop defer mode, in any sequence.
function Deferrable:stop_defer()  -- Stop defer mode.
    fw.log("Map: stop defer")
    local deferrer = Deferrable.c_owner

    if deferrer == self then
        Deferrable.c_owner = self.m_next
        self.m_next = false
        if not Deferrable.c_owner then
            Deferrable.c_slot_index = 0
            fw.defer_stop()
        end
        return
    end

    while deferrer do
        if deferrer.m_next == self then
            deferrer.m_next = self.m_next
            self.m_next = false
            return
        end
        deferrer = deferrer.m_next
    end

    assert( nil, "deferrer not found" )
end

function Deferrable:_other_event(is_press)
    local deferrer = Deferrable.c_owner
    assert( deferrer )

    -- Snapshot the chain before the chain traversing below. This ensures that any
    -- start_defer()/stop_defer() calls made from the loop (via on_other_press/release())
    -- do not affect the traversing.
    local snapshot = {}
    local n = 0
    while deferrer do
        n = n + 1
        snapshot[n] = deferrer
        deferrer = deferrer.m_next
    end

    -- Traverse the chain to call on_other_press/release() from outer to inner.
    for i = 1, n do
        local result
        if is_press then
            result = snapshot[i]:on_other_press()
        else
            result = snapshot[i]:on_other_release()
        end

        -- If a deferrer chooses to handle the event immediately, stop traversal and
        -- return its result (true).
        if result then return result end
    end
end

-------- Timer
-- Timer(owner, on_timeout) binds the given handler to its owner at initialization.
-- The handler function is captured once; replacing owner.on_timeout does not rebind it.
-- A one-shot handler receives only the owner; its return value is ignored.
-- A repeating handler also receives elapsed milliseconds since the epoch; a truthy
-- return value resets the epoch to the current time when the timer restarts.
Timer = Class()

function Timer:init(owner, on_timeout)
    assert( type(on_timeout) == "function", "on_timeout not a function" )
    -- m_ctimer holds a userdata instance of the internal C++ class `_timer_t`.
    self.m_ctimer = fw.timer_create()
    self.m_callback = function(...) return on_timeout(owner, ...) end
end

-- Start or restart the timer, setting its epoch to the current time. If `repeated` is
-- true, the timer will automatically restart after each expiration. Returns 0 as the
-- initial elapsed time since the epoch.
function Timer:start_timer(timeout_ms, repeated)
    assert( timeout_ms % 1 == 0 and timeout_ms > 0, "timeout_ms not a positive integer" )
    return fw.timer_start(self.m_ctimer, self.m_callback, timeout_ms, repeated)
end

-- Stop the timer; returns true if the timer is active, or false if the timer was
-- expired or never started.
function Timer:stop_timer()
    return fw.timer_stop(self.m_ctimer)
end

-- Return the elapsed time since the epoch if the timer is active, or nil otherwise.
function Timer:time_now()
    return fw.timer_now(self.m_ctimer)
end

-------- TapHold
-- TapHold(key1, key2 [, flavor] [, tapping_term_ms]) behaves as either key1 or key2,
-- depending on whether the key is tapped or held:
--  - If tapped (released before tapping_term_ms), key1 is triggered.
--  - If held longer than tapping_term_ms, key2 is triggered.
-- If any other key is pressed or released during tapping_term_ms, the decision depends
-- on the optional "interrupt" flavor. Multiple flavors can be combined using bitwise OR.

-- Flavors
TapOnPress      = 0x1
-- If any other key is pressed during tapping_term_ms, the tap behavior is triggered
-- (key1 is tapped).

HoldOnPress     = 0x2
-- If any other key is pressed during tapping_term_ms, the hold behavior is triggered
-- (key2 is held). This prioritizes over TapOnPress.

TapOnRelease    = 0x4
-- If any other key is released during tapping_term_ms, the tap behavior is triggered
-- (key1 is tapped).

HoldOnRelease   = 0x8
-- If any other key is released during tapping_term_ms, the hold behavior is triggered
-- (key2 is held). This prioritizes over TapOnRelease.

QuickRelease    = 0x10
-- If any other key was pressed before the TapHold key and then released during
-- tapping_term_ms, it is released immediately and does not affect the tap/hold decision.
-- This flavor can be combined with TapOnRelease and HoldOnRelease to limit their
-- effects to the (other) keys that are both pressed and released during tapping_term_ms.

HoldIsTap       = 0x20
-- When the hold behavior is triggered, key2 is tapped as OneShot instead of being held.

TapHold = Class(Deferrable)

function TapHold:init(map_tap, map_hold, flavor, tapping_term_ms)
    Deferrable.init(self)
    self.m_timer = Timer(self, self.on_timeout)

    self.m_map_tap = self.to_keymap(map_tap)
    self.m_flavor = flavor or 0
    if self.m_flavor & HoldIsTap ~= 0 then
        self.m_map_hold = OneShot(map_hold)
    else
        self.m_map_hold = self.to_keymap(map_hold)
    end
    self.m_map_chosen = false
    self.m_tapping_term_ms = tapping_term_ms or TAPPING_TERM_MS
    self.m_my_slot = 0  -- This keymap's own slot, recorded in on_press().
end

function TapHold:help_decide(map_to_choose)
    self.m_timer:stop_timer()
    self:stop_defer()
    -- If map_to_choose is itself a deferrer, its on_press() -> start_defer() reads
    -- Base.c_current_slot_index to establish/extend the chain, so point it at our own
    -- slot around _press() (when deciding from on_other_press/release() it otherwise
    -- holds the interrupting key's slot). This is what lets a TapHold nest another
    -- deferrer, like TapSeq. Save/restore scopes the override to just _press(), keeping
    -- the interrupting key's slot correct for the rest of _other_event() (e.g. a sibling
    -- deferrer's QuickRelease check) and the driver's dispatch afterward.
    local current_slot = Base.c_current_slot_index
    Base.c_current_slot_index = self.m_my_slot
    map_to_choose:_press()
    Base.c_current_slot_index = current_slot
    self.m_map_chosen = map_to_choose
end

function TapHold:decide_tap()
    self:help_decide(self.m_map_tap)
end

function TapHold:decide_hold()
    self:help_decide(self.m_map_hold)
end

function TapHold:on_press()
    self.m_my_slot = Base.c_current_slot_index
    fw.log("TapHold [%d] on_press()", self.m_my_slot)
    assert( self.m_map_chosen == false )
    self.m_timer:start_timer(self.m_tapping_term_ms)
    self:start_defer()
end

function TapHold:on_release()
    fw.log("TapHold [%d] on_release()", self.m_my_slot)
    if not self.m_map_chosen then
        -- Note: During defer mode, on_release() - rather than on_other_release() - is
        -- called on the deferrer (Deferrable.c_owner). In this case, the deferrer's
        -- on_release() may be invoked *before* any deferred events are processed,
        -- potentially disrupting the original event order - e.g. the deferrer's release
        -- occurring before other presses.
        --
        -- This is acceptable because on release, we trigger both _press() and _release()
        -- together for m_map_tap (the tapping key), not for m_map_hold (the holding
        -- key), and the tapping key's release timing isn't critical.
        --
        -- However, if the tapping key were sensitive to release timing (e.g. a
        -- modifier), we would need to modify the keymap driver to notify the deferrer
        -- twice upon its release: once to trigger the tapping key's press (via e.g.
        -- bool on_early_release()), and again to trigger its normal release (via
        -- on_release()).
        fw.log("TapHold [%d] decide tap on release", self.m_my_slot)
        self:decide_tap()
    end

    self.m_map_chosen:_release()
    self.m_map_chosen = false
end

function TapHold:on_timeout()
    fw.log("TapHold [%d] decide hold on timeout", self.m_my_slot)
    self:decide_hold()
end

function TapHold:on_other_press()
    if self.m_flavor & HoldOnPress ~= 0 then
        fw.log("TapHold [%d] decide hold on other press", self.m_my_slot)
        self:decide_hold()

    elseif self.m_flavor & TapOnPress ~= 0 then
        fw.log("TapHold [%d] decide tap on other press", self.m_my_slot)
        self:decide_tap()
    end
end

function TapHold:on_other_release()
    if self.m_flavor & QuickRelease ~= 0 then
        if not fw.defer_is_pending(Base.c_current_slot_index, true) then
            -- Note: Returning true here releases the other key immediately, while
            -- delaying the deferrer's tap/hold decision. This causes the press for
            -- m_map_tap or m_map_hold to occur *after* the other key's release,
            -- disrupting the original event order. While this is generally acceptable,
            -- it may cause unintended behavior - for example, if the other key is a
            -- modifier, it could be released prematurely.
            return true
        end
    end

    if self.m_flavor & HoldOnRelease ~= 0 then
        fw.log("TapHold [%d] decide hold on other release", self.m_my_slot)
        self:decide_hold()

    elseif self.m_flavor & TapOnRelease ~= 0 then
        fw.log("TapHold [%d] decide tap on other release", self.m_my_slot)
        self:decide_tap()
    end
end

-------- TapDance
-- Similar to QMK's ACTION_TAP_DANCE_FN_ADVANCED(), only function names differ.
--  • on_press() is called each time the TapDance key is pressed.
--  • on_finish() is invoked when the tap dance finishes:
--      - either after tapping_term_ms has elapsed since the last press,
--      - or when any other key is pressed within tapping_term_ms.
--    If the key is already released, on_release() follows immediately; otherwise it
--    waits until the key is released.
--  • Alternatively, calling finish() manually (e.g. from on_press()) finishes the tap
--    dance. In this case, on_finish() is skipped and on_release() will be called later
--    when the TapDance key is physically released.
--  • Thus, on_release() is always called - either after on_finish(), or following a
--    manual finish() plus key release.
--  • Typical call sequence:
--    on_press(), on_press(), ..., [on_finish()], on_release().
--  • Use self.m_step in on_press/finish/release() to get the current tap count.
TapDance = Class(Deferrable)

function TapDance:init(tapping_term_ms)
    Deferrable.init(self)
    self.m_timer = Timer(self, self.on_timeout)

    -- m_step is incremented just before each on_press() call, and reset to 0 after
    -- on_release().
    self.m_step = 0
    -- Although m_step = 0 could signify the dance has finished, we use a separate flag
    -- so that on_release() can still access m_step during its execution.
    self.m_is_finished = true
    -- Finish the outer dance before a nested TapHold reaches its default hold timeout.
    self.m_tapping_term_ms = tapping_term_ms or (TAPPING_TERM_MS - 2)
    self.m_my_slot = 0  -- This keymap's own slot, recorded in on_proxy_press().
end

-- Preserve Base's shared press count while routing transitions through the dance
-- handlers. Subclasses such as TapSeq customize on_press()/on_release() instead.
function TapDance:_press()
    self.m_press_count = self.m_press_count + 1
    if self.m_press_count == 1 then
        self:on_proxy_press()
    end
end

function TapDance:_release()
    self.m_press_count = self.m_press_count - 1
    if self.m_press_count == 0 then
        self:on_proxy_release()
    end
end

-- Todo: Would it be better to add a parameter to on_finish() to indicate whether
-- on_finish() was called from on_timeout() or from on_other_press() (i.e. interrupted by
-- other key)?
function TapDance:on_finish() end

function TapDance:finish()
    fw.log("TapDance [%d] finish()", self.m_my_slot)
    -- Will skip calling on_finish().
    self.m_timer:stop_timer()
    self:stop_defer()
    self.m_is_finished = true
end

function TapDance:on_proxy_press()
    self.m_step = self.m_step + 1
    self.m_my_slot = Base.c_current_slot_index
    fw.log("TapDance [%d] on_proxy_press() m_step=%d", self.m_my_slot, self.m_step)
    if self.m_step == 1 then
        assert( self.m_is_finished )
        self.m_is_finished = false  -- Start the dance.
        self:start_defer()
    end

    self.m_timer:start_timer(self.m_tapping_term_ms)  -- (Re)start the timer.
    self:on_press()
end

function TapDance:on_proxy_release()
    fw.log("TapDance [%d] on_proxy_release() m_step=%d", self.m_my_slot, self.m_step)
    if self.m_is_finished then
        self:on_release()
        self.m_step = 0
    end
end

function TapDance:on_timeout()
    fw.log("TapDance [%d] on_other_press/timeout()", self.m_my_slot)
    self:stop_defer()
    local current_slot = Base.c_current_slot_index
    Base.c_current_slot_index = self.m_my_slot
    self.m_is_finished = true  -- Finish the dance.
    self:on_finish()
    if not self:is_pressed() then
        self:on_release()  -- Trigger a late release notification.
        self.m_step = 0
    end
    Base.c_current_slot_index = current_slot
end

function TapDance:on_other_press()
    self.m_timer:stop_timer()
    self:on_timeout()
end

-------- TapSeq
-- TapSeq(key1, key2, ... [, tapping_term_ms]) triggers sequential tap actions based on
-- the number of presses:
--   - key1 is sent on the first tap,
--   - key2 on the second tap,
--   - and so on.
-- If the TapSeq key is held at step n (i.e. pressed and held beyond tapping_term_ms),
-- then key_n is pressed and held instead of tapped.
TapSeq = Class(TapDance)

function TapSeq:init(...)
    local args = {...}
    local tapping_term_ms = nil
    if type(args[#args]) == "number" then
        tapping_term_ms = args[#args]
        args[#args] = nil
    end

    TapDance.init(self, tapping_term_ms)
    self.m_map_tap = {}
    for i, map in ipairs(args) do
        self.m_map_tap[i] = self.to_keymap(map)
    end
end

function TapSeq:on_press()
    if self.m_step > 1 then
        self.m_map_tap[self.m_step - 1]:_release()
    end

    self.m_map_tap[self.m_step]:_press()

    if self.m_step == #self.m_map_tap then
        self:finish()
    end
end

function TapSeq:on_release()
    self.m_map_tap[self.m_step]:_release()
end
