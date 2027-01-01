//! Android host. State is exclusive to the Activity's main thread. All
//! blocking I/O happens in Wire. No Rust pointers are stored by the JVM.
use crate::tv::{
    backdrop,
    metrics::{Caption, Captions},
};
use crate::{
    art::{Color, Path, fade},
    matrix::Matrix,
    tv::{Key, Output, Scene, draw::Surface},
    wire::Wire,
};
use jni::{
    JNIEnv,
    errors::Result,
    objects::{GlobalRef, JMethodID, JObject, JString, JValue},
    signature::{Primitive, ReturnType},
    sys::{jboolean, jint, jlong, jvalue},
};
use std::{cell::RefCell, collections::HashMap, time::Instant};

fn f(n: f32) -> jvalue {
    jvalue { f: n }
}
fn i(n: i32) -> jvalue {
    jvalue { i: n }
}
fn obj(o: &JObject<'_>) -> jvalue {
    jvalue { l: o.as_raw() }
}

// Only these signatures go through the fast path. Resolve them on startup,
// not in the inner drawing loop. All other method calls use checked JNI.
struct Pens {
    fill: GlobalRef,
    stroke: GlobalRef,
    light: GlobalRef,
    regular: GlobalRef,
    medium: GlobalRef,
    wallpaper: GlobalRef,
    dst: GlobalRef,
    avatar: GlobalRef,
    strings: Captions<GlobalRef>,
    image_dst: GlobalRef,
    set_dst: JMethodID,
    clip: JMethodID,
    last_color: [Option<u32>; 4],
    last_width: Option<f32>,
    last_size: [Option<f32>; 2],
    gradients: HashMap<u32, GlobalRef>,
    codes: Option<(String, GlobalRef)>,
    rect: JMethodID,
    line: JMethodID,
    circle: JMethodID,
    arc: JMethodID,
    text: JMethodID,
    translate: JMethodID,
    rotate: JMethodID,
    scale: JMethodID,
    save: JMethodID,
    restore: JMethodID,
    color: JMethodID,
    width: JMethodID,
    size: JMethodID,
    measure: JMethodID,
    alpha: JMethodID,
    solid: JMethodID,
    bitmap: JMethodID,
}

impl Pens {
    fn new(env: &mut JNIEnv, avatar: &JObject) -> Result<Self> {
        let mut pen = || {
            let p = env.new_object("android/graphics/Paint", "(I)V", &[JValue::Int(3)])?;
            env.new_global_ref(p)
        };
        let (fill, stroke, light, regular, medium) = (pen()?, pen()?, pen()?, pen()?, pen()?);
        let style = env
            .get_static_field(
                "android/graphics/Paint$Style",
                "STROKE",
                "Landroid/graphics/Paint$Style;",
            )?
            .l()?;
        let cap = env
            .get_static_field(
                "android/graphics/Paint$Cap",
                "ROUND",
                "Landroid/graphics/Paint$Cap;",
            )?
            .l()?;
        env.call_method(
            &stroke,
            "setStyle",
            "(Landroid/graphics/Paint$Style;)V",
            &[JValue::Object(&style)],
        )?;
        env.call_method(
            &stroke,
            "setStrokeCap",
            "(Landroid/graphics/Paint$Cap;)V",
            &[JValue::Object(&cap)],
        )?;
        for (font, name) in [(&regular, "sans-serif"), (&medium, "sans-serif-medium")] {
            let family = env.new_string(name)?;
            let face = env
                .call_static_method(
                    "android/graphics/Typeface",
                    "create",
                    "(Ljava/lang/String;I)Landroid/graphics/Typeface;",
                    &[JValue::Object(&family), JValue::Int(0)],
                )?
                .l()?;
            env.call_method(
                font,
                "setTypeface",
                "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;",
                &[JValue::Object(&face)],
            )?;
        }
        let canvas = env.find_class("android/graphics/Canvas")?;
        let paint = env.find_class("android/graphics/Paint")?;
        let wallpaper = Self::bitmap(
            env,
            &backdrop::pixels(),
            backdrop::WIDTH as i32,
            backdrop::HEIGHT as i32,
        )?;
        env.call_method(&wallpaper, "setHasAlpha", "(Z)V", &[JValue::Bool(0)])?;
        let dst = env.new_object(
            "android/graphics/RectF",
            "(FFFF)V",
            &[
                JValue::Float(0.),
                JValue::Float(0.),
                JValue::Float(1920.),
                JValue::Float(1080.),
            ],
        )?;
        let dst = env.new_global_ref(dst)?;
        let image_dst = env.new_object("android/graphics/RectF", "()V", &[])?;
        Ok(Self{fill,stroke,light,regular,medium,wallpaper,dst,
            image_dst:env.new_global_ref(image_dst)?,
            set_dst:env.get_method_id("android/graphics/RectF","set","(FFFF)V")?,
            clip:env.get_method_id(&canvas,"clipRect","(FFFF)Z")?,
            last_color:[None;4],last_width:None,last_size:[None;2],
            avatar:env.new_global_ref(avatar)?,strings:Captions::default(),gradients:HashMap::new(),codes:None,
            rect:env.get_method_id(&canvas,"drawRoundRect","(FFFFFFLandroid/graphics/Paint;)V")?,
            line:env.get_method_id(&canvas,"drawLine","(FFFFLandroid/graphics/Paint;)V")?,
            circle:env.get_method_id(&canvas,"drawCircle","(FFFLandroid/graphics/Paint;)V")?,
            arc:env.get_method_id(&canvas,"drawArc","(FFFFFFZLandroid/graphics/Paint;)V")?,
            text:env.get_method_id(&canvas,"drawText","(Ljava/lang/String;FFLandroid/graphics/Paint;)V")?,
            translate:env.get_method_id(&canvas,"translate","(FF)V")?,
            rotate:env.get_method_id(&canvas,"rotate","(F)V")?,
            scale:env.get_method_id(&canvas,"scale","(FF)V")?,
            save:env.get_method_id(&canvas,"save","()I")?,
            restore:env.get_method_id(&canvas,"restore","()V")?,
            solid:env.get_method_id(&canvas,"drawColor","(I)V")?,
            bitmap:env.get_method_id(&canvas,"drawBitmap","(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/RectF;Landroid/graphics/Paint;)V")?,
            color:env.get_method_id(&paint,"setColor","(I)V")?,
            width:env.get_method_id(&paint,"setStrokeWidth","(F)V")?,
            alpha:env.get_method_id(&paint,"setAlpha","(I)V")?,
            size:env.get_method_id(&paint,"setTextSize","(F)V")?,
            measure:env.get_method_id(&paint,"measureText","(Ljava/lang/String;)F")?,
        })
    }

    fn caption(&mut self, env: &mut JNIEnv, s: &str) -> Option<&mut Caption<GlobalRef>> {
        self.strings.resolve(s, || {
            let local = env.auto_local(env.new_string(s).ok()?);
            env.new_global_ref(&local).ok()
        })
    }
    fn shader(&mut self, env: &mut JNIEnv, c: u32) -> Option<GlobalRef> {
        let rgb = c & 0xffffff;
        if let Some(g) = self.gradients.get(&rgb) {
            return Some(g.clone());
        }
        let clamp = env
            .get_static_field(
                "android/graphics/Shader$TileMode",
                "CLAMP",
                "Landroid/graphics/Shader$TileMode;",
            )
            .ok()?
            .l()
            .ok()?;
        let v = env
            .new_object(
                "android/graphics/RadialGradient",
                "(FFFIILandroid/graphics/Shader$TileMode;)V",
                &[
                    JValue::Float(0.),
                    JValue::Float(0.),
                    JValue::Float(256.),
                    JValue::Int((0xff000000 | rgb) as i32),
                    JValue::Int(rgb as i32),
                    JValue::Object(&clamp),
                ],
            )
            .ok()?;
        let pen = env
            .new_object("android/graphics/Paint", "(I)V", &[JValue::Int(1)])
            .ok()?;
        env.call_method(
            &pen,
            "setShader",
            "(Landroid/graphics/Shader;)Landroid/graphics/Shader;",
            &[JValue::Object(&v)],
        )
        .ok()?;
        let g = env.new_global_ref(&pen).ok()?;
        self.gradients.insert(rgb, g.clone());
        Some(g)
    }
    fn qr(&mut self, env: &mut JNIEnv, url: &str) -> Option<GlobalRef> {
        if let Some((_, b)) = self.codes.as_ref().filter(|(prev, _)| prev == url) {
            return Some(b.clone());
        }
        let q = Matrix::new(url)?;
        let n = q.side;
        let scale = 12usize;
        let width = (n * scale) as i32;
        let mut pixels = vec![-1; (n * scale).pow(2)];
        for y in 0..n * scale {
            for x in 0..n * scale {
                if q.cells[(y / scale) * n + x / scale] {
                    pixels[y * n * scale + x] = 0xff090e19u32 as i32;
                }
            }
        }
        let g = Self::bitmap(env, &pixels, width, width).ok()?;
        self.codes = Some((url.to_owned(), g.clone()));
        Some(g)
    }
    fn bitmap(env: &mut JNIEnv, pixels: &[i32], width: i32, height: i32) -> Result<GlobalRef> {
        let array = env.new_int_array(pixels.len() as i32)?;
        env.set_int_array_region(&array, 0, pixels)?;
        let fmt = env
            .get_static_field(
                "android/graphics/Bitmap$Config",
                "ARGB_8888",
                "Landroid/graphics/Bitmap$Config;",
            )?
            .l()?;
        let b = env
            .call_static_method(
                "android/graphics/Bitmap",
                "createBitmap",
                "([IIILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;",
                &[
                    JValue::Object(&array),
                    JValue::Int(width),
                    JValue::Int(height),
                    JValue::Object(&fmt),
                ],
            )?
            .l()?;
        env.new_global_ref(b)
    }
}
struct Board<'s, 'local> {
    env: &'s mut JNIEnv<'local>,
    canvas: &'s JObject<'local>,
    p: &'s mut Pens,
    a: f32,
}
impl Board<'_, '_> {
    fn set(&mut self, pen: &GlobalRef, method: JMethodID, param: jvalue) {
        // SAFETY: always a resolved Paint setter (I)V or (F)V above.
        let _ = unsafe {
            self.env.call_method_unchecked(
                pen,
                method,
                ReturnType::Primitive(Primitive::Void),
                &[param],
            )
        };
    }
    fn paint_color(&mut self, pen: &GlobalRef, slot: usize, col: u32) {
        let resolved = fade(col, self.a);
        if self.p.last_color[slot] != Some(resolved) {
            self.set(pen, self.p.color, i(resolved as i32));
            self.p.last_color[slot] = Some(resolved);
        }
    }
    fn ink(&mut self, stroke: Option<f32>, col: u32) -> jvalue {
        let pen = if let Some(w) = stroke {
            let p = self.p.stroke.clone();
            if self.p.last_width != Some(w) {
                self.set(&p, self.p.width, f(w));
                self.p.last_width = Some(w);
            }
            p
        } else {
            self.p.fill.clone()
        };
        self.paint_color(&pen, usize::from(stroke.is_some()), col);
        obj(pen.as_obj())
    }
    fn font(&mut self, medium: bool, size: f32) -> GlobalRef {
        let pen = if medium {
            self.p.medium.clone()
        } else {
            self.p.regular.clone()
        };
        let slot = medium as usize;
        if self.p.last_size[slot] != Some(size) {
            self.set(&pen, self.p.size, f(size));
            self.p.last_size[slot] = Some(size);
        }
        pen
    }
    fn draw(&mut self, method: JMethodID, args: &[jvalue]) {
        // SAFETY: packed locally to the matching Canvas signature in Pens.
        let _ = unsafe {
            self.env.call_method_unchecked(
                self.canvas,
                method,
                ReturnType::Primitive(Primitive::Void),
                args,
            )
        };
    }
    fn image(&mut self, b: &GlobalRef, center: [f32; 2], sz: f32) {
        let [x, y] = center;
        let r = sz * 0.5;
        // SAFETY: this RectF is owned solely by the main thread. drawBitmap
        // records its bounds before returning. The wallpaper uses another one.
        let result = unsafe {
            self.env.call_method_unchecked(
                &self.p.image_dst,
                self.p.set_dst,
                ReturnType::Primitive(Primitive::Void),
                &[f(x - r), f(y - r), f(x + r), f(y + r)],
            )
        };
        if result.is_ok() {
            self.set(
                &self.p.light.clone(),
                self.p.alpha,
                i((self.a * 255.) as i32),
            );
            self.draw(
                self.p.bitmap,
                &[
                    obj(b.as_obj()),
                    obj(&JObject::null()),
                    obj(self.p.image_dst.as_obj()),
                    obj(self.p.light.as_obj()),
                ],
            );
        }
    }
}
impl Path for Board<'_, '_> {
    fn rect(&mut self, [x, y, u, v]: [f32; 4], r: f32, c: u32) {
        let pen = self.ink(None, c);
        self.draw(self.p.rect, &[f(x), f(y), f(u), f(v), f(r), f(r), pen]);
    }
    fn line(&mut self, [x, y, u, v]: [f32; 4], w: f32, c: u32) {
        let pen = self.ink(Some(w), c);
        self.draw(self.p.line, &[f(x), f(y), f(u), f(v), pen]);
    }
    fn circle(&mut self, x: f32, y: f32, r: f32, c: u32) {
        let pen = self.ink(None, c);
        self.draw(self.p.circle, &[f(x), f(y), f(r), pen]);
    }
    fn arc(&mut self, [x, y]: [f32; 2], r: f32, [a, s]: [f32; 2], w: f32, c: u32) {
        let pen = self.ink(Some(w), c);
        self.draw(
            self.p.arc,
            &[
                f(x - r),
                f(y - r),
                f(x + r),
                f(y + r),
                f(a),
                f(s),
                jvalue { z: 0 },
                pen,
            ],
        );
    }
    fn glow(&mut self, [x, y]: [f32; 2], radius: f32, c: Color) {
        if let Some(pen) = self.p.shader(self.env, c) {
            self.set(&pen, self.p.alpha, i((fade(c, self.a) >> 24) as i32));
            self.push(x, y, radius / 256., 0.);
            self.draw(self.p.circle, &[f(0.), f(0.), f(256.), obj(pen.as_obj())]);
            self.pop();
        }
    }
    fn push(&mut self, x: f32, y: f32, scale: f32, degrees: f32) {
        // SAFETY: Canvas.save()I, receiver is a live Canvas from View.onDraw.
        let _ = unsafe {
            self.env.call_method_unchecked(
                self.canvas,
                self.p.save,
                ReturnType::Primitive(Primitive::Int),
                &[],
            )
        };
        if x != 0. || y != 0. {
            self.draw(self.p.translate, &[f(x), f(y)]);
        }
        if scale != 1. {
            self.draw(self.p.scale, &[f(scale), f(scale)]);
        }
        if degrees != 0. {
            self.draw(self.p.rotate, &[f(degrees)]);
        }
    }
    fn pop(&mut self) {
        self.draw(self.p.restore, &[]);
    }
}

impl Surface for Board<'_, '_> {
    fn clip(&mut self, [x, y, u, v]: [f32; 4]) {
        // SAFETY: Canvas.clipRect(FFFF)Z, bounded by the surrounding save/restore.
        let _ = unsafe {
            self.env.call_method_unchecked(
                self.canvas,
                self.p.clip,
                ReturnType::Primitive(Primitive::Boolean),
                &[f(x), f(y), f(u), f(v)],
            )
        };
    }
    fn opacity(&mut self, a: f32) {
        self.a = a.clamp(0., 1.);
    }
    fn backdrop(&mut self) {
        self.set(&self.p.light.clone(), self.p.alpha, i(255));
        self.draw(
            self.p.bitmap,
            &[
                obj(self.p.wallpaper.as_obj()),
                obj(&JObject::null()),
                obj(self.p.dst.as_obj()),
                obj(self.p.light.as_obj()),
            ],
        );
    }
    fn clear(&mut self, c: u32) {
        self.draw(self.p.solid, &[i(c as i32)]);
    }
    fn qr(&mut self, url: &str, center: [f32; 2], sz: f32) {
        if let Some(code) = self.p.qr(self.env, url) {
            self.image(&code, center, sz);
        }
    }
    fn brand(&mut self, center: [f32; 2], sz: f32) {
        self.image(&self.p.avatar.clone(), center, sz);
    }
    fn text(&mut self, s: &str, [x, y]: [f32; 2], sz: f32, medium: bool, c: Color) {
        let Some(msg) = self.p.caption(self.env, s).map(|t| t.value.clone()) else {
            return;
        };
        let pen = self.font(medium, sz);
        self.paint_color(&pen, 2 + medium as usize, c);
        self.draw(
            self.p.text,
            &[obj(msg.as_obj()), f(x), f(y), obj(pen.as_obj())],
        );
    }
    fn width(&mut self, s: &str, sz: f32, medium: bool) -> f32 {
        let pen = self.font(medium, sz);
        let method = self.p.measure;
        let Some(msg) = self.p.caption(self.env, s) else {
            return 0.;
        };
        if let Some(w) = msg.width(medium, sz) {
            return w;
        }
        // SAFETY: Paint.measureText(Ljava/lang/String;)F with the same
        // typeface and size as the corresponding drawText call.
        let result = unsafe {
            self.env.call_method_unchecked(
                &pen,
                method,
                ReturnType::Primitive(Primitive::Float),
                &[obj(msg.value.as_obj())],
            )
        }
        .and_then(|v| v.f());
        if let Ok(width) = result {
            msg.measured(medium, sz, width);
            width
        } else {
            0.
        }
    }
}

struct Host {
    token: i64,
    clock: Instant,
    scene: Scene,
    wire: Wire,
    pens: Pens,
    narration: Option<(crate::model::Stage, Option<crate::tv::Control>, bool)>,
}
std::thread_local! {
    // Android's key-based TLS expands this const initializer into a non-const shim.
    #[allow(clippy::missing_const_for_thread_local)]
    static ACTIVE: RefCell<Option<Host>> = const { RefCell::new(None) };
}
static SERIAL: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(1);

fn with_active<T: Default>(id: i64, op: impl FnOnce(&mut Host, u64) -> T) -> T {
    ACTIVE.with(|slot| {
        let Ok(mut state) = slot.try_borrow_mut() else {
            return T::default();
        };
        let Some(app) = state.as_mut().filter(|h| h.token == id) else {
            return T::default();
        };
        op(app, app.clock.elapsed().as_millis() as u64)
    })
}
pub(crate) fn setup_target(
    id: i64,
) -> Option<(crate::model::Stage, Option<crate::tv::Control>, bool, bool)> {
    with_active(id, |host, _| {
        let s = &host.scene;
        Some((
            s.client.stage,
            s.selected(),
            s.is_editing(),
            s.client.manual(),
        ))
    })
}
fn dispatch(env: &mut JNIEnv, owner: &JObject, scene: &mut Scene) -> Result<()> {
    while let Some(action) = scene.next_output() {
        match action {
            Output::Film(name, pos) => {
                let jname = env.new_string(name)?;
                env.call_method(
                    owner,
                    "playFilm",
                    "(Ljava/lang/String;I)V",
                    &[JValue::Object(&jname), JValue::Int(pos as i32)],
                )?;
            }
            Output::Hide => {
                env.call_method(owner, "hideFilm", "()V", &[])?;
            }
            Output::Finish => {
                env.call_method(owner, "finishSetup", "()V", &[])?;
            }
            Output::Scan | Output::StopScan => {
                env.call_method(
                    owner,
                    "pairRemote",
                    "(Z)V",
                    &[JValue::Bool((action == Output::Scan).into())],
                )?;
            }
        }
    }
    Ok(())
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_createSetup(
    mut env: JNIEnv,
    _owner: JObject,
    avatar: JObject,
    manual: jboolean,
) -> jlong {
    let Ok(pens) = Pens::new(&mut env, &avatar) else {
        return 0;
    };
    let token = SERIAL.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    ACTIVE.with(|cell| {
        cell.replace(Some(Host {
            token,
            clock: Instant::now(),
            scene: Scene::new(manual != 0),
            narration: None,
            wire: Wire::new(8080),
            pens,
        }))
    });
    token
}
#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_destroySetup(
    _env: JNIEnv,
    _owner: JObject,
    id: jlong,
) {
    ACTIVE.with(|cell| {
        let mut slot = cell.borrow_mut();
        if slot.as_ref().is_some_and(|s| s.token == id) {
            *slot = None;
        }
    });
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_drawSetup<'a>(
    mut env: JNIEnv<'a>,
    owner: JObject<'a>,
    id: jlong,
    canvas: JObject<'a>,
    width: jint,
    height: jint,
) -> jint {
    with_active(id, |host, now| {
        let s = &mut host.scene;
        let w = &host.wire;
        while let Some((req, v)) = w.poll() {
            s.client.response(req, v, now);
        }
        s.step(now);
        let current = (s.client.stage, s.selected(), s.is_editing());
        if host.narration != Some(current) {
            host.narration = Some(current);
            let _ =
                crate::narration::android::wizard(&mut env, id, current.0, current.1, current.2);
        }
        while let Some(req) = s.client.take() {
            if let Some(req) = w.send(req) {
                s.client.response(req, None, now);
            }
        }
        let _ = dispatch(&mut env, &owner, s);
        if width <= 0 || height <= 0 {
            return 100;
        }
        let (x, y) = (width as f32, height as f32);
        let scale = (x / 1920.).min(y / 1080.);
        let mut painter = Board {
            env: &mut env,
            canvas: &canvas,
            p: &mut host.pens,
            a: 1.,
        };
        painter.push(
            (x - 1920. * scale) * 0.5,
            (y - 1080. * scale) * 0.5,
            scale,
            0.,
        );
        s.render(&mut painter, now);
        painter.pop();
        s.delay(now)
    })
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_keySetup(
    _env: JNIEnv,
    _owner: JObject,
    id: jlong,
    code: jint,
    ch: jint,
    repeat: jint,
) -> jboolean {
    with_active(id, |host, now| {
        if let Some(k) = Key::android(code, ch) {
            if matches!(k, Key::Letter(_) | Key::Erase) && !host.scene.is_editing() {
                return 0;
            }
            host.scene.key(k, repeat > 0, now);
            1
        } else {
            0
        }
    })
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_videoReady(
    _env: JNIEnv,
    _owner: JObject,
    id: jlong,
    ok: jboolean,
) {
    with_active(id, |host, now| host.scene.film_event(ok != 0, now));
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_pairState(
    mut env: JNIEnv,
    _owner: JObject,
    id: jlong,
    state: JString,
) {
    let Ok(value) = env.get_string(&state) else {
        return;
    };
    let state: String = value.into();
    with_active(id, |host, now| host.scene.pair_result(&state, now));
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_stopSetup(
    mut env: JNIEnv,
    owner: JObject,
    id: jlong,
) {
    with_active(id, |host, _| {
        host.scene.pause();
        let _ = dispatch(&mut env, &owner, &mut host.scene);
    });
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_heroBounds(
    env: JNIEnv,
    _owner: JObject,
    width: jint,
    height: jint,
) -> jni::sys::jintArray {
    let Ok(a) = env.new_int_array(4) else {
        return std::ptr::null_mut();
    };
    let _ = env.set_int_array_region(&a, 0, &crate::tv::draw::hero_bounds(width, height));
    a.into_raw()
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_com_openstation_launcher_SetupWizardActivity_drawHero<'a>(
    mut env: JNIEnv<'a>,
    _owner: JObject<'a>,
    id: jlong,
    canvas: JObject<'a>,
    width: jint,
) -> jboolean {
    with_active(id, |host, now| {
        if width <= 0 {
            return 0;
        }
        let mut p = Board {
            env: &mut env,
            canvas: &canvas,
            p: &mut host.pens,
            a: 1.,
        };
        p.push(0., 0., width as f32 / crate::tv::draw::HERO_SIDE, 0.);
        let running = host.scene.render_art(&mut p, now);
        p.pop();
        running.into()
    })
}
