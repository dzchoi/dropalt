-- Normalize and validate the completed keymap layout once, after all user definitions
-- have loaded. Also resolve keymap-associated lamps to their final physical slots.
assert( #Base.c_keymap_table == KEY_LED_COUNT )
for i, keymap in ipairs(Base.c_keymap_table) do
    keymap = Base.to_keymap(keymap)
    -- It should be an instance of Base.
    assert( type(keymap) == "table" and type(keymap._press) == "function",
        "keymaps["..i.."] not valid" )
    Base.c_keymap_table[i] = keymap

    if keymap._lamp then
        keymap._lamp.m_slot_index = i
        keymap._lamp = nil
    end
end
Base.to_keymap = nil

--[[ Enable this for further Lua memory optimization.
-- Class constructors and .init() methods aren't needed after loading finishes. Keep
-- global bindings only for classes with their own static variables (c_* members).
-- Instance and parent metatables retain the classes and inherited methods they need;
-- inherited c_* members do not require another global binding for the subclass.
for name, class in pairs(_ENV) do
    if type(class) == "table" and rawget(class, "__index") == class then
        rawset(class, "init", nil)
        rawset(getmetatable(class), "__call", nil)

        for member in pairs(class) do
            -- ["c_", "c`") contains exactly strings prefixed with "c_".
            if member >= "c_" and member < "c`" then
                goto continue
            end
        end

        rawset(_ENV, name, nil)
        ::continue::
    end
end
Class = nil
--]]



-- Core keymap driver (engine) responsible for processing key events and dispatching
-- them to user-defined mappings.
local function handle_key_event(slot_index, is_press)
    Base.c_current_slot_index = slot_index
    local press_or_release = is_press and "press" or "release"

    local deferrer = Deferrable.c_owner
    if deferrer then
        -- In defer mode, if the event targets the deferrer, execute it immediately.
        if slot_index == Deferrable.c_slot_index then
            fw.log("Map: [%d] handle deferrer %s", slot_index, press_or_release)

        -- In defer mode, if the event targets a slot other than the deferrer's, notify
        -- the deferrer first.
        else
            fw.log("Map: [%d] handle other %s @[%d]",
                Deferrable.c_slot_index, press_or_release, slot_index)
            if not deferrer:_other_event(is_press) then
                return
            end

            -- If the deferrer has opted not to defer this event by returning a truthy value,
            -- execute it immediately.
            fw.log("Map: [%d] execute immediate %s", slot_index, press_or_release)
        end

        -- Note: Those two cases of executing events immediately during defer mode can
        -- disrupt the original key event order. See notes in TapHold.

    -- Execute the event if in normal mode.
    else
        fw.log("Map: [%d] handle %s", slot_index, press_or_release)
    end

    -- Note: Effect:_press/_release are keyed by physical slot, and the edge-triggered
    -- matrix guarantees strictly alternating press/release per slot, so they're
    -- inherently 1:1 balanced - no instance-level gating needed. Per-slot correctness
    -- (incl. lamp interaction) is enforced by Effect's c_lamp_lit_slots guard.
    if is_press then
        Effect.c_active_effect:_press(slot_index)
        Base.c_keymap_table[slot_index]:_press()
    else
        Effect.c_active_effect:_release(slot_index)
        Base.c_keymap_table[slot_index]:_release()
    end

    -- If we were in defer mode, remove the latest deferred event from the event queue,
    -- since it has already executed - either on the deferrer or on another slot.
    -- Note: This deferred event (just peeked) should have .slot_index equal to the
    -- current slot_index. See the while-loop in main_thread.
    if deferrer then
        Deferrable.remove_last()
    end
end

-- Driver for keyboard indicator lamps, responsible for managing their on/off states.
local function handle_lamp_state(lamp_state)
    -- Compute the difference between the old and new states.
    lamp_state = lamp_state ~ Lamp.c_current_lamp_state
    -- Store the new state to c_current_lamp_state.
    Lamp.c_current_lamp_state = Lamp.c_current_lamp_state ~ lamp_state

    local lamp_id = 1  -- Starting from LAMP_NUMLOCK.
    while lamp_state ~= 0 do
        if lamp_state & 1 ~= 0 then
            local lamp = Lamp.c_lamp_slots[lamp_id]
            while lamp do
                if Lamp.is_lamp_active(lamp_id) then
                    Effect.c_lamp_lit_slots[lamp.m_slot_index] = true
                    Effect.c_active_effect:on_lamp_active(lamp.m_slot_index)
                    lamp:on_lamp_active()

                else
                    Effect.c_active_effect:on_lamp_inactive(lamp.m_slot_index)
                    Effect.c_lamp_lit_slots[lamp.m_slot_index] = nil
                    lamp:on_lamp_inactive()
                end

                lamp = lamp.m_next
            end
        end

        lamp_state = lamp_state >> 1
        lamp_id = lamp_id + 1
    end
end



-- Return a module table with the keymap and lamp drivers.
return {handle_key_event, handle_lamp_state}
