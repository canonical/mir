/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

use cxx::SharedPtr;
use std::collections::HashMap;
use std::sync::Arc;
use std::sync::Mutex;

use input::AsRaw;

use crate::{
    DeviceCapability, EventBuilder, EventBuilderWrapper, InputDevice, InputSink, MirEvent,
    MirPointerAcceleration, MirPointerHandedness, MirTouchAction, MirTouchTooltype,
    MirTouchpadClickMode, MirTouchpadScrollMode, PlatformBridge, PointerSettings,
    SetPointerSettingsData, TouchpadSettingsData,
};

/// The libinput device.
pub struct LibinputDevice {
    // The id of the device.
    pub device_id: i32,

    /// The current state of the device, which must be thread safe.
    pub state: Arc<Mutex<LibinputDeviceState>>,

    /// A reference to the bridge that communicates with C++.
    pub bridge: SharedPtr<PlatformBridge>,
}

impl LibinputDevice {
    pub fn start(&mut self, input_sink: *mut InputSink, event_builder: *mut EventBuilder) {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!("LibinputDevice::start: unable to acquire state lock; lock poisoned");
            return;
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!(
                "LibinputDevice::start: device id {} not found",
                self.device_id
            );
            return;
        };

        if let Some(nn) = std::ptr::NonNull::new(input_sink) {
            device_info.input_sink = Some(InputSinkPtr(nn));
        } else {
            eprintln!("LibinputDevice::start: input_sink pointer is null; not starting sink");
        }

        if event_builder.is_null() {
            eprintln!(
                "LibinputDevice::start: event_builder pointer is null; not creating event builder"
            );
        } else {
            // # Safety
            //
            // Calling create_event_builder_wrapper with a raw pointer is unsafe.
            device_info.event_builder = Some(EventBuilderWrapperPtr(unsafe {
                self.bridge.create_event_builder_wrapper(event_builder)
            }));
        }
    }

    pub fn stop(&mut self) {}

    pub fn get_device_info(&self) -> Box<LibinputDeviceMetadata> {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!(
                "LibinputDevice::get_device_info: unable to acquire state lock; lock poisoned"
            );
            return Box::new(LibinputDeviceMetadata::default());
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!(
                "LibinputDevice::get_device_info: device id {} not found",
                self.device_id
            );
            return Box::new(LibinputDeviceMetadata::default());
        };

        let capabilities = device_info.capabilities;

        Box::new(LibinputDeviceMetadata {
            name: device_info.device.name().to_string(),
            unique_id: format!(
                "{} {} {} {}",
                device_info.device.name(),
                device_info.device.sysname(),
                device_info.device.id_vendor(),
                device_info.device.id_product()
            ),
            capabilities,
            valid: true,
        })
    }

    pub fn get_pointer_settings(&self) -> Box<PointerSettings> {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!(
                "LibinputDevice::get_pointer_settings: unable to acquire state lock; lock poisoned"
            );
            return Box::new(PointerSettings {
                has_error: true,
                ..Default::default()
            });
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!(
                "Attempting to get pointer settings from a device that is not pointer capable."
            );
            return Box::new(PointerSettings::default());
        };

        if !device_info
            .device
            .has_capability(input::DeviceCapability::Pointer)
        {
            eprintln!(
                "Attempting to get pointer settings from a device that is not pointer capable."
            );
            return Box::new(PointerSettings::default());
        }

        let handedness = if device_info.device.config_left_handed() {
            MirPointerHandedness::mir_pointer_handedness_left.repr
        } else {
            MirPointerHandedness::mir_pointer_handedness_right.repr
        };

        let acceleration = match device_info.device.config_accel_profile() {
            Some(input::AccelProfile::Adaptive) => {
                MirPointerAcceleration::mir_pointer_acceleration_adaptive.repr
            }
            Some(_) => MirPointerAcceleration::mir_pointer_acceleration_none.repr,
            None => {
                eprintln!("Acceleration profile should be provided, but none is.");
                MirPointerAcceleration::mir_pointer_acceleration_none.repr
            }
        };

        let acceleration_bias = device_info.device.config_accel_speed();

        Box::new(PointerSettings {
            is_set: true,
            handedness,
            cursor_acceleration_bias: acceleration_bias,
            acceleration,
            horizontal_scroll_scale: device_info.scroll_state.x_scroll_scale,
            vertical_scroll_scale: device_info.scroll_state.y_scroll_scale,
            has_error: false,
        })
    }

    pub fn set_pointer_settings(&self, settings: &SetPointerSettingsData) {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!(
                "LibinputDevice::set_pointer_settings: unable to acquire state lock; lock poisoned"
            );
            return;
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!("Unable to set the pointer settings because the device was not found.");

            return;
        };

        if !device_info
            .device
            .has_capability(input::DeviceCapability::Pointer)
        {
            eprintln!("Device does not have the pointer capability.");
            return;
        }

        let left_handed =
            settings.handedness == MirPointerHandedness::mir_pointer_handedness_left.repr;
        let _ = device_info.device.config_left_handed_set(left_handed);

        let accel_profile = match settings.acceleration {
            x if x == MirPointerAcceleration::mir_pointer_acceleration_adaptive.repr => {
                input::AccelProfile::Adaptive
            }
            _ => input::AccelProfile::Flat,
        };
        let _ = device_info.device.config_accel_set_profile(accel_profile);
        let _ = device_info
            .device
            .config_accel_set_speed(settings.cursor_acceleration_bias);
        device_info.scroll_state.x_scroll_scale = settings.horizontal_scroll_scale;
        device_info.scroll_state.y_scroll_scale = settings.vertical_scroll_scale;
    }

    pub fn get_touchpad_settings(&self) -> TouchpadSettingsData {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!(
                "LibinputDevice::get_touchpad_settings: unable to acquire state lock; lock poisoned"
            );
            return TouchpadSettingsData::default();
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!(
                "LibinputDevice::get_touchpad_settings: device id {} not found",
                self.device_id
            );
            return TouchpadSettingsData::default();
        };

        if device_info.capabilities & DeviceCapability::touchpad.repr == 0 {
            return TouchpadSettingsData::default();
        }

        let device = &device_info.device;

        let click_mode = match device.config_click_method() {
            Some(input::ClickMethod::ButtonAreas) => {
                MirTouchpadClickMode::mir_touchpad_click_mode_area_to_click
            }
            Some(input::ClickMethod::Clickfinger) => {
                MirTouchpadClickMode::mir_touchpad_click_mode_finger_count
            }
            _ => MirTouchpadClickMode::mir_touchpad_click_mode_none,
        };

        let scroll_mode = match device.config_scroll_method() {
            Some(input::ScrollMethod::TwoFinger) => {
                MirTouchpadScrollMode::mir_touchpad_scroll_mode_two_finger_scroll
            }
            Some(input::ScrollMethod::Edge) => {
                MirTouchpadScrollMode::mir_touchpad_scroll_mode_edge_scroll
            }
            Some(input::ScrollMethod::OnButtonDown) => {
                MirTouchpadScrollMode::mir_touchpad_scroll_mode_button_down_scroll
            }
            _ => MirTouchpadScrollMode::mir_touchpad_scroll_mode_none,
        };

        TouchpadSettingsData {
            is_set: true,
            click_mode: click_mode.repr,
            scroll_mode: scroll_mode.repr,
            button_down_scroll_button: device.config_scroll_button() as i32,
            tap_to_click: device.config_tap_enabled(),
            disable_while_typing: device.config_dwt_enabled(),
            disable_with_mouse: device.config_send_events_mode()
                == input::SendEventsMode::DISABLED_ON_EXTERNAL_MOUSE,
            middle_mouse_button_emulation: device.config_middle_emulation_enabled(),
        }
    }

    pub fn set_touchpad_settings(&self, settings: &TouchpadSettingsData) {
        let Ok(mut guard) = self.state.lock() else {
            eprintln!(
                "LibinputDevice::set_touchpad_settings: unable to acquire state lock; lock poisoned"
            );
            return;
        };

        let Some(device_info) = guard.find_device_by_id(self.device_id) else {
            eprintln!("Unable to set the touchpad settings because the device was not found.");
            return;
        };

        if device_info.capabilities & DeviceCapability::touchpad.repr == 0 {
            eprintln!("Device does not have the touchpad capability.");
            return;
        }

        let device: &mut input::Device = &mut device_info.device;

        apply_scroll_mode(device, settings.scroll_mode);
        if settings.button_down_scroll_button != 0 {
            let _ = device.config_scroll_set_button(settings.button_down_scroll_button as u32);
        }

        apply_click_mode(device, settings.click_mode);

        let _ = device.config_tap_set_enabled(settings.tap_to_click);
        let _ = device.config_dwt_set_enabled(settings.disable_while_typing);
        let _ = device.config_send_events_set_mode(if settings.disable_with_mouse {
            input::SendEventsMode::DISABLED_ON_EXTERNAL_MOUSE
        } else {
            input::SendEventsMode::ENABLED
        });
        let _ = device.config_middle_emulation_set_enabled(settings.middle_mouse_button_emulation);
    }
}

fn apply_scroll_mode(device: &mut input::Device, scroll_mode: i32) {
    let method = match scroll_mode {
        x if x == MirTouchpadScrollMode::mir_touchpad_scroll_mode_none.repr => {
            Some(input::ScrollMethod::NoScroll)
        }
        x if x == MirTouchpadScrollMode::mir_touchpad_scroll_mode_two_finger_scroll.repr => {
            Some(input::ScrollMethod::TwoFinger)
        }
        x if x == MirTouchpadScrollMode::mir_touchpad_scroll_mode_edge_scroll.repr => {
            Some(input::ScrollMethod::Edge)
        }
        x if x == MirTouchpadScrollMode::mir_touchpad_scroll_mode_button_down_scroll.repr => {
            Some(input::ScrollMethod::OnButtonDown)
        }
        // The input crate has no circular scroll method.
        _ => None,
    };

    let applied = method.is_some_and(|method| device.config_scroll_set_method(method).is_ok());
    if !applied {
        let default_method = device.config_scroll_default_method();
        eprintln!(
            "On device '{}': Failed to set scroll mode to {}, using default ({:?})",
            device.name(),
            scroll_mode,
            default_method
        );
        if let Some(default_method) = default_method {
            let _ = device.config_scroll_set_method(default_method);
        }
    }
}

fn apply_click_mode(device: &mut input::Device, click_mode: i32) {
    let method = match click_mode {
        x if x == MirTouchpadClickMode::mir_touchpad_click_mode_area_to_click.repr => {
            Some(input::ClickMethod::ButtonAreas)
        }
        x if x == MirTouchpadClickMode::mir_touchpad_click_mode_finger_count.repr => {
            Some(input::ClickMethod::Clickfinger)
        }
        _ => None,
    };

    if !set_click_method(device, method) {
        let default_method = device.config_click_default_method();
        eprintln!(
            "On device '{}': Failed to set click mode to {}, using default ({:?})",
            device.name(),
            click_mode,
            default_method
        );
        set_click_method(device, default_method);
    }
}

/// Sets the click method, where `None` is libinput's "no click method".
fn set_click_method(device: &mut input::Device, method: Option<input::ClickMethod>) -> bool {
    match method {
        Some(method) => device.config_click_set_method(method).is_ok(),
        // The input crate cannot express LIBINPUT_CONFIG_CLICK_METHOD_NONE, so call libinput directly.
        // # Safety
        //
        // `device` owns a reference to a live libinput_device for the duration of this call, and
        // LIBINPUT_CONFIG_CLICK_METHOD_NONE is a valid libinput_config_click_method.
        None => unsafe {
            input::ffi::libinput_device_config_click_set_method(
                device.as_raw_mut(),
                input::ffi::libinput_config_click_method_LIBINPUT_CONFIG_CLICK_METHOD_NONE,
            ) == input::ffi::libinput_config_status_LIBINPUT_CONFIG_STATUS_SUCCESS
        },
    }
}

pub fn device_capabilities(device: &input::Device) -> u32 {
    // # Safety
    //
    // `udev_device` takes its udev context from the device itself rather than from a caller
    // supplied context, so the context mismatch that `udev_device` warns about cannot happen.
    let Some(udev_device) = (unsafe { device.udev_device() }) else {
        let mut capabilities = 0;
        if device.has_capability(input::DeviceCapability::Keyboard) {
            capabilities |= DeviceCapability::keyboard.repr | DeviceCapability::alpha_numeric.repr;
        }
        if device.has_capability(input::DeviceCapability::Pointer) {
            capabilities |= DeviceCapability::pointer.repr;
        }
        if device.has_capability(input::DeviceCapability::Touch) {
            capabilities |= DeviceCapability::touchscreen.repr;
        }
        return capabilities;
    };

    // libinput has no "touchpad" capability natively (they are just reported as pointers).
    // So, we reach down into udev to map the properties to the device capability.
    let mappings = [
        ("ID_INPUT_MOUSE", DeviceCapability::pointer.repr),
        ("ID_INPUT_TOUCHSCREEN", DeviceCapability::touchscreen.repr),
        (
            "ID_INPUT_TOUCHPAD",
            DeviceCapability::touchpad.repr | DeviceCapability::pointer.repr,
        ),
        ("ID_INPUT_JOYSTICK", DeviceCapability::joystick.repr),
        ("ID_INPUT_KEY", DeviceCapability::keyboard.repr),
        ("ID_INPUT_KEYBOARD", DeviceCapability::alpha_numeric.repr),
    ];

    mappings
        .iter()
        .filter(|(property, _)| {
            udev_device
                .property_value(property)
                .and_then(|value| value.to_str())
                .and_then(|value| value.trim().parse::<i32>().ok())
                .is_some_and(|value| value != 0)
        })
        .fold(0, |capabilities, (_, capability)| capabilities | capability)
}

pub struct ScrollState {
    pub x_accum: f64,
    pub y_accum: f64,
    pub x_scroll_scale: f64,
    pub y_scroll_scale: f64,
}

impl Default for ScrollState {
    fn default() -> Self {
        Self {
            x_accum: 0.0,
            y_accum: 0.0,
            x_scroll_scale: 1.0,
            y_scroll_scale: 1.0,
        }
    }
}

pub struct LibinputDeviceState {
    pub known_devices: Vec<LibinputDeviceInfo>,
    pub next_device_id: i32,
}

impl LibinputDeviceState {
    pub fn find_device_by_id(&mut self, id: i32) -> Option<&mut LibinputDeviceInfo> {
        self.known_devices.iter_mut().find(|d| d.id == id)
    }
}

pub struct LibinputDeviceInfo {
    pub id: i32,
    /// The device node path (e.g. `/dev/input/event0`), stored so that
    /// `path_remove_device` can find this entry by devnode.
    pub devnode: String,
    pub device: LibinputDeviceHandle,
    pub capabilities: u32,
    pub input_device: InputDevicePtr,
    pub input_sink: Option<InputSinkPtr>,
    pub event_builder: Option<EventBuilderWrapperPtr>,
    pub button_state: u32,
    pub pointer_x: f32,
    pub pointer_y: f32,
    pub scroll_state: ScrollState,
    pub touch_properties: HashMap<u32, ContactData>,
    /// Input events that arrived before device registration completed (before
    /// `event_builder` was set). These are processed once `start()` is called.
    /// See: https://github.com/canonical/mir/pull/4780
    pub deferred_events: Vec<LibinputEventHandle>,
}

#[derive(Default, Copy, Clone)]
pub struct ContactData {
    pub action: MirTouchAction,
    pub tooltype: MirTouchTooltype,
    pub x: f32,
    pub y: f32,
    pub major: f32,
    pub minor: f32,
    pub pressure: f32,
    pub orientation: f32,
    pub down_notified: bool,
}

/// Metadata about a libinput device.
///
/// This is provided to Mir upon request.
#[derive(Default)]
pub struct LibinputDeviceMetadata {
    name: String,
    unique_id: String,
    capabilities: u32,
    valid: bool,
}

impl LibinputDeviceMetadata {
    pub fn valid(&self) -> bool {
        self.valid
    }

    pub fn name(&self) -> &str {
        &self.name
    }

    pub fn unique_id(&self) -> &str {
        &self.unique_id
    }

    pub fn capabilities(&self) -> u32 {
        self.capabilities
    }
}

// cxx's SharedPtr and UniquePtr wrapping opaque C++ types do not automatically
// implement Send or Sync, because Rust cannot verify thread-safety of the
// underlying C++ objects. However, we know that the C++ side is thread-safe,
// and all access is guarded by a Mutex. We therefore wrap the problematic types
// in newtypes and assert Send + Sync on those.
pub struct InputSinkPtr(pub std::ptr::NonNull<InputSink>);
impl InputSinkPtr {
    pub fn handle_input(&mut self, event: &cxx::SharedPtr<MirEvent>) {
        // # Safety
        //
        // Calling new_unchecked is unsafe.
        let pinned = unsafe { std::pin::Pin::new_unchecked(self.0.as_mut()) };
        pinned.handle_input(event);
    }
}

pub struct InputDevicePtr(pub cxx::SharedPtr<InputDevice>);
impl Clone for InputDevicePtr {
    fn clone(&self) -> Self {
        InputDevicePtr(self.0.clone())
    }
}
impl std::ops::Deref for InputDevicePtr {
    type Target = cxx::SharedPtr<InputDevice>;
    fn deref(&self) -> &Self::Target {
        &self.0
    }
}

pub struct EventBuilderWrapperPtr(pub cxx::UniquePtr<EventBuilderWrapper>);
impl EventBuilderWrapperPtr {
    pub fn pin_mut(&mut self) -> std::pin::Pin<&mut EventBuilderWrapper> {
        self.0.pin_mut()
    }
}

/// Newtype wrapper for [`input`] structures.
pub struct LibinputHandle<T>(pub T);
impl<T> LibinputHandle<T> {
    /// Consume the wrapper, and produce the inner value.
    pub fn into_inner(self) -> T {
        self.0
    }
}
impl<T> std::ops::Deref for LibinputHandle<T> {
    type Target = T;
    fn deref(&self) -> &Self::Target {
        &self.0
    }
}
impl<T> std::ops::DerefMut for LibinputHandle<T> {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.0
    }
}
impl<T> From<T> for LibinputHandle<T> {
    fn from(value: T) -> Self {
        Self(value)
    }
}

/// Newtype wrapper around [`input::Device`] to allow asserting [`Send`] and [`Sync`].
pub type LibinputDeviceHandle = LibinputHandle<input::Device>;

/// Newtype wrapper around [`input::Event`] to allow asserting [`Send`] and [`Sync`].
pub type LibinputEventHandle = LibinputHandle<input::Event>;

// # Safety
//
// These impls are unsafe because we are asserting that Send and Sync are valid.
// This is sound because the underlying C++ objects are thread-safe, and all
// access is serialised through the Mutex wrapping LibinputDeviceState.
unsafe impl Send for InputSinkPtr {}
unsafe impl Sync for InputSinkPtr {}
unsafe impl Send for InputDevicePtr {}
unsafe impl Sync for InputDevicePtr {}
unsafe impl Send for EventBuilderWrapperPtr {}
unsafe impl Sync for EventBuilderWrapperPtr {}
unsafe impl Send for LibinputDeviceHandle {}
unsafe impl Sync for LibinputDeviceHandle {}
unsafe impl Send for LibinputEventHandle {}
unsafe impl Sync for LibinputEventHandle {}
