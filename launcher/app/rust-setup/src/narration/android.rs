//! All entry points below run on the launcher's main looper. Java objects
//! live on the Android side. Rust holds no Activity, View or JNI references.
use super::{Action, Control, Environment, Narrator, Stage, input};
use jni::{
    JNIEnv,
    errors::Result,
    objects::{JObject, JString, JValue},
    sys::{jboolean, jint, jlong, jstring},
};
use serde_json::json;
use std::{
    cell::{Cell, RefCell},
    time::Instant,
};

const ENGINE: &str = "com.k2fsa.sherpa.onnx.tts.engine";

thread_local! {
    static READER: RefCell<Narrator> = RefCell::default();
    static CLOCK: Instant = Instant::now();
    // On Android the generated TLS shim is flagged even for const initializers.
    #[allow(clippy::missing_const_for_thread_local)]
    static WIZARD: Cell<i64> = const { Cell::new(0) };
}

fn ms() -> u64 {
    CLOCK.with(|c| c.elapsed().as_millis() as u64)
}

fn bool_method(env: &mut JNIEnv, obj: &JObject, name: &str) -> Result<bool> {
    env.call_method(obj, name, "()Z", &[])?.z()
}

fn label(env: &mut JNIEnv, target: &JObject) -> Result<Option<String>> {
    if target.is_null()
        || !bool_method(env, target, "isShown")?
        || !bool_method(env, target, "isFocused")?
    {
        return Ok(None);
    }
    // Platform single-choice dialogs focus the ListView, not the row.
    let row;
    let target = if env.is_instance_of(target, "android/widget/ListView")? {
        row = env
            .call_method(target, "getSelectedView", "()Landroid/view/View;", &[])?
            .l()?;
        if row.is_null() || !bool_method(env, &row, "isShown")? {
            return Ok(None);
        }
        &row
    } else {
        target
    };
    // Never call getText() or getContentDescription() on editors, their
    // controls, or embedded web content. A secure window is filtered by the port.
    let mut node = env.new_local_ref(target)?;
    for _ in 0..32 {
        if node.is_null() || !env.is_instance_of(&node, "android/view/View")? {
            break;
        }
        if env.is_instance_of(&node, "android/webkit/WebView")?
            || env.is_instance_of(&node, "android/widget/EditText")?
            || bool_method(env, &node, "onCheckIsTextEditor")?
        {
            return Ok(None);
        }
        if env.is_instance_of(&node, "android/widget/TextView")? {
            let transform = env
                .call_method(
                    &node,
                    "getTransformationMethod",
                    "()Landroid/text/method/TransformationMethod;",
                    &[],
                )?
                .l()?;
            if !transform.is_null()
                && env.is_instance_of(
                    &transform,
                    "android/text/method/PasswordTransformationMethod",
                )?
            {
                return Ok(None);
            }
            let input = env.call_method(&node, "getInputType", "()I", &[])?.i()?;
            if matches!(input & 0xfff, 0x81 | 0x91 | 0xe1 | 0x12) {
                return Ok(None);
            }
        }
        node = env
            .call_method(&node, "getParent", "()Landroid/view/ViewParent;", &[])?
            .l()?;
    }
    if !node.is_null() && env.is_instance_of(&node, "android/view/View")? {
        return Ok(None);
    }
    let mut value = env
        .call_method(
            target,
            "getContentDescription",
            "()Ljava/lang/CharSequence;",
            &[],
        )?
        .l()?;
    if value.is_null() && env.is_instance_of(target, "android/widget/TextView")? {
        value = env
            .call_method(target, "getText", "()Ljava/lang/CharSequence;", &[])?
            .l()?;
    }
    if value.is_null() || env.call_method(&value, "length", "()I", &[])?.i()? > 120 {
        return Ok(None);
    }
    let s = JString::from(
        env.call_method(&value, "toString", "()Ljava/lang/String;", &[])?
            .l()?,
    );
    let raw: String = env.get_string(&s)?.into();
    let enabled = bool_method(env, target, "isEnabled")?;
    let selected = bool_method(env, target, "isSelected")?;
    let checked = if env.is_instance_of(target, "android/widget/Checkable")? {
        Some(bool_method(env, target, "isChecked")?)
    } else {
        None
    };
    Ok(input::label(&raw, enabled, selected, checked))
}

fn deliver(env: &mut JNIEnv, port: &JObject, actions: Vec<Action>) -> Result<()> {
    for action in actions {
        let (command, value, ticket) = match &action {
            Action::Save(true) => ("enable", "", 0),
            Action::Save(false) => ("disable", "", 0),
            Action::Stop => ("stop", "", 0),
            Action::Release => ("release", "", 0),
            Action::Refocus => ("focus", "", 0),
            Action::WizardBack => ("back", "", 0),
            Action::Start(id) => ("start", ENGINE, *id),
            Action::Speak(label, id) => ("say", label.as_str(), *id),
            Action::Clip(name, id) => ("clip", *name, *id),
            Action::Announce(text) => ("announce", *text, 0),
            Action::Timer(id, delay) => {
                env.call_method(
                    port,
                    "timer",
                    "(JI)V",
                    &[JValue::Long(*id as i64), JValue::Int(*delay)],
                )?;
                continue;
            }
        };
        let cmd = env.new_string(command)?;
        let arg = env.new_string(value)?;
        env.call_method(
            port,
            "perform",
            "(Ljava/lang/String;Ljava/lang/String;J)V",
            &[
                JValue::Object(&cmd),
                JValue::Object(&arg),
                JValue::Long(ticket as i64),
            ],
        )?;
    }
    Ok(())
}

pub(crate) fn wizard(
    env: &mut JNIEnv,
    id: i64,
    stage: Stage,
    selected: Option<Control>,
    editing: bool,
) -> Result<()> {
    if WIZARD.get() != id {
        return Ok(());
    }
    let now = ms();
    let mut actions = Vec::new();
    READER.with_borrow_mut(|n| {
        n.wizard(stage, selected, editing, now, &mut actions);
        n.pump(now, &mut actions);
    });
    if !actions.is_empty() {
        let port = env
            .get_static_field(
                "com/openstation/launcher/MenuNarrator",
                "INSTANCE",
                "Lcom/openstation/launcher/MenuNarrator;",
            )?
            .l()?;
        deliver(env, &port, actions)?;
    }
    Ok(())
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_MenuNarrator_gesture(
    mut env: JNIEnv,
    owner: JObject,
    key: jint,
    action: jint,
    repeat: jint,
    cancelled: jboolean,
    eligible: jboolean,
    now: jlong,
) -> jboolean {
    let setup = crate::android::setup_target(WIZARD.get());
    let mut out = Vec::new();
    let (consume, toggle) = READER.with_borrow_mut(|n| {
        n.key(
            now as u64,
            key == 4,
            action,
            eligible != 0 && repeat == 0 && cancelled == 0 && !setup.is_some_and(|s| s.2),
            setup.is_some_and(|s| s.3),
            &mut out,
        )
    });
    if toggle {
        let _ = env.call_method(&owner, "toggle", "()V", &[]);
    } else {
        let _ = deliver(&mut env, &owner, out);
    }
    consume.into()
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_MenuNarrator_event(
    mut env: JNIEnv,
    port: JObject,
    kind: JString,
    token: jlong,
    bits: jint,
    data: JString,
    target: JObject,
) -> jstring {
    let now = ms();
    let Ok(operation) = env.get_string(&kind).map(String::from) else {
        return std::ptr::null_mut();
    };
    if operation == "engine" {
        return env
            .new_string(ENGINE)
            .ok()
            .map_or(std::ptr::null_mut(), |s| s.into_raw());
    }
    let environment = Environment {
        spoken: bits & 1 != 0,
        dialogue: bits & 2 != 0,
        installed: bits & 4 != 0,
    };
    let token = token as u64;
    let mut out = Vec::new();
    let focus = if operation == "focus"
        && !environment.spoken
        && !environment.dialogue
        && READER.with_borrow(Narrator::available)
    {
        match label(&mut env, &target) {
            Ok(v) => v,
            Err(_) => {
                let _ = env.exception_clear();
                None
            }
        }
    } else {
        None
    };
    let remote = if operation == "remote" {
        let Some(value) = env
            .get_string(&data)
            .ok()
            .map(String::from)
            .and_then(|raw| input::request(&raw))
        else {
            return std::ptr::null_mut();
        };
        value
    } else {
        None
    };
    let response = READER.with_borrow_mut(|n| {
        n.environment(environment, &mut out);
        match operation.as_str() {
            "init" => n.enabled = token != 0,
            "resume" => {
                WIZARD.set(token as i64);
                n.resume(&mut out);
            }
            "blur" => {
                WIZARD.set(0);
                n.blur(&mut out);
            }
            "pause" => {
                WIZARD.set(0);
                n.pause(&mut out);
            }
            "wizard" => {
                if let Some((stage, selected, editing, _)) =
                    crate::android::setup_target(WIZARD.get())
                {
                    n.wizard(stage, selected, editing, now, &mut out);
                }
            }
            "toggle" => n.apply(!n.enabled, &mut out),
            "remote" => {
                if let Some(value) = remote {
                    n.apply(value, &mut out)
                }
            }
            "focus" => n.focus(focus, now, &mut out),
            "ready" | "failed" => n.initialized(token, operation == "ready", &mut out),
            "done" | "error" => n.finished(token, operation == "done", &mut out),
            "timer" => n.timer(token, &mut out),
            _ => (),
        }
        n.pump(now, &mut out);
        (operation == "remote").then(|| {
            json!({"cmd":"menu_narration","enabled":n.enabled,"state":n.state()}).to_string()
        })
    });
    if deliver(&mut env, &port, out).is_err() {
        let _ = env.exception_clear();
        return std::ptr::null_mut();
    }
    response
        .and_then(|s| env.new_string(s).ok())
        .map_or(std::ptr::null_mut(), |s| s.into_raw())
}
