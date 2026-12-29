# التقرير الهندسي الشامل — تدقيق المعمارية الاستراتيجية العميقة
# Mupen64Plus-Next / n64-local-netplay

- **التاريخ:** 2026-12-29
- **المستودع:** `knkimon-lang/mupen64plus-libretro-nx` · **الفرع:** `n64-local-netplay` · **HEAD المدقّق:** `21f8f831773dc76325f7b22313d13ca703fc0858`
- **الأساس المحمي:** `develop = 8623e490a8773fcb6c10f424cebbdb0ac44e88ea` (لم يُمس)
- **نوع العمل:** تدقيق read-only شامل (لم يُعدَّل أي كود أثناءه)
- **تصنيف الأدلة:** 【حقيقة】= موثقة في المصدر الملتزم بأرقام أسطر · 【استنتاج】= حاجة لاختبار · 【توصية】= رأي هندسي

هذا المستند يحفظ التقرير الهندسي العربي الكامل (18 قسماً) + ملحق GLideN64 + نتائج إعادة التحقق،
ليستمر العمل من حالة الـ implementation الفعلية لا من ملخصات تحقيق قديمة.

---

## 0) منهجية التدقيق

- إعادة تحقق مستقلة من تقرير A–M السابق: كل النتائج الحرجة (F1, F2, F7, F8, F9, F10) أُعيد فحصها
  على مصدر HEAD الملتزم — **6/6 صمدت، صفر تصحيحات**.
- تحقيق جديد في ثلاثة مسارات لم يغطها التدقيق السابق: نواة المحاكاة (mupen64plus-core)،
  سطح libretro/الواجهة/البناء، وGLideN64 — كلها موثقة أدناه بأرقام أسطر.
- المقارنة blob-sha لـ40 ملف مصدري محلي مقابل HEAD: ‏38 مطابقة تامة + فروق newline ختامية
  فقط في ملفين (حُسمت لاحقاً).
- كل عمليات GitHub كانت GET حصراً؛ لا كتابة على المستودع أثناء التدقيق.

---

## 1) حالة المستودع المتحققة

| البند | القيمة |
|---|---|
| `n64-local-netplay` HEAD | `21f8f831773dc76325f7b22313d13ca703fc0858` ✓ |
| `develop` HEAD | `8623e490a8773fcb6c10f424cebbdb0ac44e88ea` ✓ (محمي، لم يُمس) |
| التقدم على develop | 32 commit ahead / 0 behind — لا PRs مفتوحة |
| نتائج الاختبارات (نفس المحتوى) | مصفوفة **773/773** (clang ‏-Werror) · CI ‏gcc **4/4** (run ‏52297084362) · إجهاد **3200×2** صفر فشل |

---

## 2) خريطة المعمارية المحدثة

```
┌────────────────────────── Frontend (RetroArch-style؛ لا تطبيق خاص) ─────────────────────────┐
│ libretro API: ‏18 معرّف environment (SET_CORE_OPTIONS_DISPLAY, GET_PERF_INTERFACE,            │
│ GET_RUMBLE_INTERFACE, GET_SYSTEM_DIRECTORY, GET_HW_RENDER(+negotiation), SET_SUBSYSTEM_INFO,  │
│ SET_SAVE_STATE_IN_BACKGROUND, GET_JIT_CAPABLE, GET_LOG_INTERFACE...) — **لا OSD** 【حقيقة】    │
│ واجهة الغش القديمة: retro_cheat_reset/set (libretro.h:4376-77) منفذة في libretro.c:2372-2415  │
└──────┬────────────────────────────────────────────────────────────────────────────────────────┘
┌──────▼────────────────────────────────────────────────────────────────────────────────────────┐
│ libretro/libretro.c: دورة الحياة + retro_run (:2152-2220: npgl_begin_frame :2177 → co_switch  │
│ :2179 → npgl_end_frame :2188 → video_cb) + اختيار RSP/plugin (:1026-1086) +                   │
│ retro_get_memory_data (:2233 يعيد rdram.dram الخام) + serialize (تحذير :2268) /               │
│ unserialize (حظر :2304) + netplay.conf من <system>/Mupen64plus/ (:1125, glue:66,184)          │
├────────────────────────────────────────────────────────────────────────────────────────────────┤
│ libretro/netplay_glue.c (npgl_*) + custom/.../emulate_game_controller_via_libretro.c           │
│   (inputGetKeys_default:406 غلاف netplay؛ mupen_input_capture_raw:423؛ كتم rumble :254         │
│    داخل فرع PLUGIN_RAW فقط :246)                                                               │
├────────────────────────────────────────────────────────────────────────────────────────────────┤
│ نواة NETPLAY (netplay/ — C نقي، صفر includes للمحاكي 【حقيقة】): proto v2 + session + udp      │
│ نواة VIEWPORT (viewport/ — C نقي): ‏detect/profiles/api/identity/isolation/netplay_viewport     │
├────────────────────────────────────────────────────────────────────────────────────────────────┤
│ mupen64plus-core:                                                                              │
│  · main.c new_vi (:816): gs_apply_cheats + netplay_check_sync[no-op] + retro_return            │
│  · r4300: pure/cached interp + NEW_DYNAREC ‏(new_dynarec.c ‏11,987 سطر؛ arm/arm64/x86/x64)      │
│  · cheat.c نشط (GameShark/Xplorer64، تطبيق per-VI، كتابة RDRAM + invalidate_r4300_cached_code) │
│  · savestates.c: ‏16.79MB مسطّح v1.9، jobs عند نقاط آمنة gen_interrupt (interrupt.c:553/668)    │
│  · rdp_core.c = سجلات DPC فقط (154 سطراً) + FB dirty tracking؛ الأوامر في video plugin          │
│  · rsp_core.c = tasks/DMA؛ ‏HLE RSP يُبنى دائماً (مفسر قوائم صوت)؛ cxd4/paraLLEl مشروطة        │
│  · debugger/: بوابة DBG، **غير مُصرَّف** لـ libretro (لا -DDBG)؛ api/debugger.c مصرف كـ stubs   │
│    ما عدا DebugMemGetPointer (:227 غير محجوب — يعيد مؤشرات خام) 【حقيقة—تحققت】                 │
│  · plugin.c: جداول ثابتة (لا dlopen أبداً 【حقيقة】)؛ gfx ‏18 دالة (DEFINE_GFX:55-96)            │
├────────────────────────────────────────────────────────────────────────────────────────────────┤
│ GLideN64 (يُصرَّف ثابتاً دائماً؛ GLES2/3/3.1 عبر GLideN64_libretro.h؛ NDK: ‏GLES3=1 اختياري):   │
│  · gDP.cpp (معالجات RDP: gDPSetTile:300، gDPLoadBlock:643...)، gSP.cpp (observers :182/198/300)│
│  · شيدرات: glsl_CombinerProgramBuilder/Impl/UniformFactory (Fast/Accurate/Common) + FXAA +      │
│    SpecialShadersFactory؛ ترجمة runtime (Builder:498/513، glsl_Utils:104-122)؛                   │
│    **كاش ثنائي per-ROM موجود**: glsl_ShaderStorage:29-74 (اسم: GLideN64.<hash>.<GLES|OpenGL>.   │
│    <keys|shaders> في user-cache-path) + إبطال (isCombinerProgramBuilderObsolete)                │
│  · Textures: TextureCache ‏(Textures.cpp) بمفتاح CRC-64 وLRU (:818 _addTexture(u64 crc)،         │
│    :2113 _calculateCRC، eviction ‏txCacheSize افتراضي 100MB)؛ GLideNHQ = HD packs/re-upscaling   │
│    (txfilter_hirestex:1230 + dump toggleDumpTex:2051 + hotkeys VI.cpp:107-140)                  │
│  · PostProcessor.cpp = مسار تأثيرات full-screen (init():67-75 gamma دائماً + FXAA؛              │
│    التطبيق في FrameBuffer.cpp:1079-1082) — يُصرَّف (:306)                                       │
│  · FrameBuffer.cpp: renderBuffer:1466 (blit عبر copyTexturedRect:1667 + overscan/letterbox      │
│    موجود :1560-1585) + hook عزل العرض ~:1587-1617 (vpi_* gated، نائم، يعدل src/dstCoord فقط)  │
│  · Debugger.cpp (41KB) = **overlay تصحيح عمال**: اعتراض renderBuffer (:1468) + addTriangles      │
│    (GraphicsDrawer.cpp:867) 【حقيقة—تصحيح】؛ DebugDump:290 + TxDbg:404 + Performance:305 مصروفة │
│  · 24 bit hack per-game (Config.h:262-286 مثل hack_Ogre64/hack_clearAloneDepthBuffer)some        │
│    تُضبط per-ROM من GLideN64.custom.ini 【سابق جاهز ل"profiles"】                                 │
│  · ViewportDetector: endFrame (VI.cpp:251) → vp_process_frame + vp_identity_observe_views (:335)│
└────────────────────────────────────────────────────────────────────────────────────────────────┘
البناء: Makefile.common:108-122 يُصرّف viewport(7)+netplay(3)+glue **بلا شروط** لكل المنصات؛
jni/Android.mk:59 يتضمن Makefile.common → الـ .so أندرويد يحتوي الكل؛ لا Java/Gradle في المستودع.
```

---

## 3) خريطة الاعتماديات على مستوى المصدر (أقوى الروابط)

| الرابطة | الاتجاه | الدليل |
|---|---|---|
| حقن الإدخال ↔ m64p plugin ABI | glue/plugin → داخلي (`BUTTONS`, `Controls[]`, `getKeys`) | plugin:406-418, :518-527; compat:65-68 |
| حدود الإطار ↔ coroutine/VI | `co_switch` ↔ `new_vi`/`retro_return` | libretro.c:2179; main.c:816-830 |
| الرندرر ↔ ذاكرة النواة | `GFX_INFO` مؤشرات خام (RDRAM/DMEM/IMEM) | plugin.c:205-262 |
| أوامر RDP → video plugin | `gln64ProcessRDPList:27` → `api().ProcessRDPList()` → ‏`RDP_ProcessRDPList` (RDP.cpp:571) → جدول `GBI.cmd[256]` per-microcode (‏GBI_SetGBI؛ F3DEX2.cpp:181-191) → معالجات رقيقة → `gDP*` | 【حقيقة】 |
| الغش → RDRAM + كاش dynarec | `cheat.c:73-85` كتابة + `invalidate_r4300_cached_code` | 【حقيقة】 |
| netplay ↔ globals الـ glue | `g_np_session`, `g_npv_*` (نسخة واحدة) | glue:82-101 |
| dynarec ↔ memory handlers | new_dynarec يmap كseg0 مباشرة عبر `memory_map[]` متجاوزاً الـ handlers (فجوة watchpoints) | new_dynarec.c:8820-8824 |
| تحويل MVP على CPU | `gSPVertex:989 → gSPTransformVector`؛ ‏GL يرى `SPVertex` بإحداثيات شاشة؛ **لا MVP uniforms** | gSP.h:34-47 — يحدد سقف تعديلات الهندسة |

**المستقل فعلاً (صفر اعتماديات محاكي):** `netplay/*`، `viewport/*`، ‏loopback tests.
**يبدو مستقلاً وهو مرتبط:** `netplay_glue.c` (‏libretro.h + plugin ABI)، ‏GLideN64 (رؤوس `inc/` + مؤشرات `GFX_INFO`)، ‏`custom/` input wrapper (builtins النواة).

---

## 4) تقييم تدقيق A–M السابق — إعادة التحقق (6/6 صمدت)

| النتيجة | الحكم على HEAD | الدليل المعاد فحصه |
|---|---|---|
| F1 ‏SYNC بلا ربط مصدر | ✓ قائمة | dispatch ‏:1070 `handle_sync(s,&pkt)` بلا `src` (بخلاف INPUT:1066/DISCONNECT:1071/PING:1072/ANNOUNCE:1074)؛ يعدل generations كل الخانات + فرض DESYNC (:834-842) |
| F2 ‏DEGRADE بلا ربط مصدر | ✓ قائمة | dispatch ‏:1075 بلا `src`؛ تحقق generation فقط (sniffable) (:933-957) |
| F7 أخطاء النقل صامتة | ✓ قائمة | poll ‏:1043-1047 — `n<0` = "队列 فارغ" بصمت |
| F8 عقد 2048 ضمني | ✓ قائمة | session.c:23 ↔ udp.c:129؛ صفر static asserts |
| F9 أسوأ انتظار 3×max_stall | ✓ قائمة | budget ‏:1140 × 4 خانات (:1326)؛ ‏max_stall يصل 2s بالتحقق (:1687) |
| F10 ‏pak/port بلا gating | ✓ قائمة | `retro_set_controller_port_device` (libretro.c:2344-2368) بلا `npgl_active()`؛ الحارس القديم ضاع |

---

## 5) النتائج الجديدة والتصحيحات (هذه الجولة)

### نتائج جديدة
- **F15 (متوسط — يجب إصلاحه قبل اختبار الأجهزة):** `retro_cheat_set`/`retro_cheat_reset`
  (libretro.c:2372-2415) موصولتان بمحرك GameShark الحي **بلا أي حارس `npgl_active()`**؛ والحارس
  القديم (`netplay_is_init`) **دائم الصفر** في بناء libretro (‏`M64P_NETPLAY` غير معرّف ⇒ stubs
  في netplay.h — تحققت). تفعيل غش على جهاز واحد أثناء جلسة ⇒ انحراف محاكاة **غير قابل للكشف**
  بـ netplay المبني على الإدخال ⇒ DESYNC صامت. **تصحيح ادعاء تقرير النواة** "cheats blocked
  during netplay" — غير صحيح لبناء libretro.
- **F16 (منخفض):** `retro_cheat_set` بلا تحقق حدود: ‏`partCount` غير محدود مقابل
  `mupenCode[256]`/`codeParts[256]` + VLA `codePartS[matchLength]` — سطر كود طويل ⇒ فيض stack.
- **F13:** `npgl_get_viewport_target` (glue:565-571) بلا مستهلك داخل الشجرة (المستهلك الفعلي
  `vpi_get_target` في FrameBuffer.cpp) — إماتة أو توصيل، يُحسم في P2.
- **F14:** أرقام README §6 قديمة (419→الحالية 773؛ session 70→80)؛ ‏`viewport_identity.c` غائب
  من قائمة ARM64-portability في CI رغم وجوده في Makefile.common:113.

### تصحيحات/تدقيقات على التقارير الوسيطة
1. **‏Debugger.cpp ليس معطلاً:** overlay تصحيح عامل (اعتراض renderBuffer ‏:1468 + addTriangles
   ‏GraphicsDrawer:867) — أصل جاهز لأدوات فحص الهندسة.
2. **مسار القوامير أدق:** الكاش الفعلي `TextureCache` (Textures.cpp) بمفاتيح CRC-64 وLRU؛
   ‏GLideNHQ = طبقة packs/HD؛ الاستبدال **موجود جزئياً اليوم** (packs + dump + hotkeys).
3. **سلسلة الإرسال أدق:** لا جدول `gSPCommand` واحد — توزيع عبر `GBI.cmd[256]` per-microcode.
4. **‏Android GLES2 افتراضياً** (‏Android.mk:52-56 ما لم يُمرر `GLES3=1`)؛ ‏GLES2 يفرض
   `enableFragmentDepthWrite=0` + `precision mediump`.
5. **legacy netplay ميت على مستوى الربط:** `main/netplay.c` مقصّى من البناء (Makefile.common:104)
   وكل استدعاءاته stubs (`M64ERR_INCOMPATIBLE`)؛ `netplay_check_sync` ‏= no-op صفري الكلفة.

---

## 6) مصفوفة الجدوى (كل الأنظمة الفرعية المقترحة)

الرموز: **موجود؟** = البنية جاهزة؛ **تبعية:** I=مستقل عن المحاكي، E=يتطلب داخل المحاكي؛
**تعقيد:** L منخفض، M متوسط، H عالٍ، R بحثي.

| # | القدرة | الملفات/الدوال | موجود؟ | الناقص | تبعية | تعقيد | مخاطر الأداء/التوافق | الاختبار |
|---|---|---|---|---|---|---|---|---|
| 1 | عارض ذاكرة | `retro_get_memory_data` (libretro.c:2233) | **نعم — يعمل اليوم** | واجهة frontend فقط | I | L | لا شيء | تصفح RA على الجهاز |
| 2 | محرر ذاكرة | نمط `cheat.c:73-85` (كتابة + invalidate) | النمط موجود (الغش) | محرر محكوم + undo + انضباط cache | E | M | كود مترجم قديم إذا نسيت الإبطال | unit (interp+dynarec) + جهاز |
| 3 | Watchpoints ‏RAM | `dbg_breakpoints.c:32-116` + `bp_checks[0x10000]` + تبديل handlers (memory.c:57-85) — كلها `#ifdef DBG` | في الشجرة، معطل | تصريف `src/debugger/` + `-DDBG` (debug builds) + **فجوة kseg0/dynarec** | E | M (kseg1) / **R** (kseg0) | فحص لكل وصول عند التفعيل | DBG build + ألعاب مستهدفة |
| 4 | تتبع تعليمات CPU | `UPDATE_DEBUGGER` (interpreters فقط)؛ `DebugDecodeOp` موجود؛ dynarec: لا | interp نعم (DBG)؛ dynarec لا | ‏-DDBG + جسر libretro؛ للتتبع الدقيق: وضع interp (`-cpucore`) | E | M (interp) / **R** (dynarec) | interp بطيء جداً ⇒ للتتبع فقط، ليس للإنتاج | مقارنة interp/dynarec traces |
| 5 | فحص مهام RSP | `do_SP_Task` (rsp_core.c:326)، ترويسة task `sp->mem[0xfc0/4]`، alist*.c ‏(HLE) | الحدود موجودة | مسجل/جسر | E | M | لا شيء عند التعطيل | HLE مقابل LLE |
| 6 | فحص أوامر RDP | `RDP_ProcessRDPList` (RDP.cpp:571) + `GBI.cmd` + معالجات gDP | seam نظيفة | مسجل أوامر | E | M | حجم السجل | ROM fixtures |
| 7 | **State hash** | `savestates.c:1626` (XXH64 على الصورة المجمعة) + xxHash في الشجرة + نمط job عبر gen_interrupt | نقطة الإدخال جاهزة | نداء Hash + نقله لـ netplay (مستقبلاً) | I | **L** | hash واحد لكل حفظ — رخيص | unit + تكامل netplay |
| 8 | **Color grading/إضاءة/تأثيرات** | `PostProcessor::init()` (‏PostProcessor.cpp:67-75) + قائمة التطبيق (FrameBuffer.cpp:1079-1082) + أنماط SpecialShadersFactory (gamma ‏:995/FXAA ‏:1000) | نقاط الحقن جاهزة ومثبتة | بارامترات profile + reload | E | **L-M** | كلفة GPU/إطار؛ ذروة ترجمة — **الكاش الثنائي موجود** | أطر A/B + قياس جهاز |
| 9 | Shader profiles per-game | `GLideN64.custom.ini` + `LoadCustomSettings` (Config_mupenplus.cpp:42-139، ‏~25 مفتاحاً per-CRC/GoodName) + 24 hack bits (Config.h:262-286) | **الآلية موجودة سلفاً** | صيغة موحدة + gating هوية + إبطال كاش الـ binaries | I/E | M | profile خاطئ ⇒ تلف بصري لا crash | انحدار بصري per-game |
| 10 | **استبدال قوامير (بلا ROM)** | `TextureCache::update()` بعد CRC (:2113) قبل `_addTexture` (:2147)؛ مسار packs قائم `txfilter_hirestex` (:1230)؛ dump ‏(`toggleDumpTex:2051`) + hotkeys (VI.cpp:107-140) | **موجود جزئياً (packs/dump)** | directory مخصص مستقل + hot reload | E | M | ذاكرة (re-upscaling) + تناسق LRU/`current[2]` | dump→replace→compare |
| 11 | تعديل geometry/models | `SPVertex` بعد التحويل (gSP.h:34)؛ `gSPVertex:989`؛ ‏`drawTriangles:849` | — | لا شيء جاهز؛ **التحويل CPU-side** (لا vertex stage على GPU) | E | **R** | خاص باللعبة؛ يكسر determinism | بحث فقط |
| 12 | تجارب فيزياء/سلوك | تتبع (#2/#3) + profiles per-game | القيم قابلة للاكتشاف | **الدلالات ليست في المحاكي** — عناوين/منطق per-game | I/E | **R** | عناوين خاطئة ⇒ crashes؛ لا وعد بفيزياء عامة | per-game، opt-in، مع استرجاع |
| 13 | Scripting | لا Lua في الشجرة؛ سياسة README: "strict rules about adding dependencies"؛ لا OSD | — | قرار: profiles بياناتية (موصى به) vs محرك مدمج | I | M (بيانات) / H (محرك) | المحرك = حجم/سطح هجوم؛ البيانات آمنة | schema validation + fuzz |
| 14 | Game modification profiles | سوابق: cheat.c (codes)، netplay.conf (files)، ‏custom.ini (per-CRC)، hack bits، COMPATIBILITY.md (أدلة) | الأنماط موجودة | صيغة موحدة + gating ‏MD5/revision + lifecycle + استرجاع | I | M | revision خاطئ ⇒ تلف؛ gating إلزامي | مصفوفة profiles per revision |
| 15 | توسيع multiplayer (4 لاعبين/adaptive delay) | session.c (slots/gen/rings كاملة) + عدادات stats موجودة (rtt/jitter/degraded/neutral) | **موجود غالباً** | تحقق أجهزة؛ adaptive delay (host-authoritative عبر SYNC)؛ حارس F15 | I | M | ‏F9 worst-case؛ multicast على routers حقيقية | runbook §6 |
| 16 | عزل viewport مُتحقق | الخط كامل نائم وبوابات (COMPATIBILITY §1 runbook) | **موجود، نائم بالتصميم** | عتاد + ROMs + تنفيذ الـ runbook ⇒ profile VERIFIED | E | M (تنفيذ) | لا شيء أثناء النوم (full screen) | runbook جهازين |

---

## 7) المعمارية الهدف الموصى بها

**التوصية: انتقال تدريجي نحو النهج C (منصة قابلة للتوسعة)** —详见 §12. الشكل العملي:

```
┌─ النواة المستقرة (دلالات مجمدة): mupen64plus-core + GLideN64 (أسطح ABI مجمدة) ─┐
│  شقوق جديدة ضيقة (additive فقط):                                                │
│   S1 dbg seam: تصريف src/debugger/ بـ -DDBG لبناءات DEBUG + جسر libretro        │
│      (ذاكرة/breakpoints/step عبر core options + تصدير log/VFS — لا hot-callbacks)│
│   S2 mod seam: محرك game profiles (بيانات فقط) يُطبق عبر بدائل cheat.c القائمة  │
│      (cheat_add_new/set_enabled + انضباط الإبطال) — لا مسار ذاكرة جديد          │
│   S3 gfx seam: بارامترات PostProcessor + مخزن shader/texture profiles (user      │
│      cache path) + reload live عبر سطح config/Hotkeys القائم                     │
│   S4 state seam: XXH64 عند savestates.c:1626 خلف savestates_job (netplay مستقبلاً)│
└──────────────────────────────────────────────────────────────────────────────────┘
┌─ الأنظمة الفرعية (مستقلة غالباً): نواة netplay (مستخرجة كما هي)، منطق viewport،
│   صيغ profiles + مدققها، بيانات RE (رموز/عناوين per-game)، عدادات diagnostics ──┐
└──────────────────────────────────────────────────────────────────────────────────┘
┌─ Adapters: libretro.c (lifecycle/options/cheats/memory export)، custom/ input
│   wrapper، GLideN64 hooks (renderBuffer/gSP/VI)، JNI مرافق لاحق (شبكة/lifecycle) ┐
└──────────────────────────────────────────────────────────────────────────────────┘
```

**قواعد الملكية:** النواة لا تستدعي الأنظمة؛ الأنظمة لا تلمس داخلي النواة إلا عبر الشقوق المسماة
(S1-S4)؛ الـ profiles بيانات فقط (تصريحية، mutable)؛ كل التجريبي **OFF افتراضياً** ومقيد
بهوية ROM (MD5+revision — نفس انضباط viewport profiles)؛ أي شيء يمس حالة المحاكاة ** ممنوع
أثناء جلسات netplay** (تعميم إصلاح F15).

---

## 8) الفصل: مستقل عن المحاكي vs تابع له

- **مستقل (حالياً بالفعل):** proto/session/transport لـ netplay، منطق viewport، صيغ profiles
  ومدققاتها، بيانات RE (جداول رموز)، schemas الـ diagnostics، اختبارات loopback.
- **تابع (يجب أن يبقى):** حقن الإدخال (plugin ABI)، وصول الذاكرة (rdram pointers/handlers)،
  تتبع CPU (hooks الـ interpreter/dynarec)، فحص RSP/RDP (seams الـ plugin)، تعديل
  shaders/textures (داخلات GLideN64)، state hash (تخطيط savestates)، تطبيق الغش (cheat.c +
  إبطال الكاش).
- **منطقة رمادية (توصية: تبقى تابعة):** فحص الصوت (seam موجود وقيمته منخفضة)، محاكاة paks،
  توقيت VI.

---

## 9) الواجهات الموصى بها وحدود الوحدات

1. `mp_adapter_libretro.h`: ست دوال (capture/serve/frame_begin/frame_end/lifecycle/is_remote_port)
   — ترسيم الحد القائم عملياً (glue + plugin wrapper).
2. `mod_profile.h`: صيغة بيانات فقط {rom_md5, revision_range, rules[{type, address/signature,
   op, value, condition}], checksum} — تُطبق عبر بدائل cheat.c؛ مدققة offline.
3. `gfx_profile.h`: {shader overrides, grading params, texture map (CRC→file)} — تستهلكها
   PostProcessor/renderBuffer/سطوح config؛ versioned + cached.
4. `dbg_bridge` (builds تصحيح فقط): عرض/تحرير ذاكرة، watchpoints، خطوة، تصدير traces عبر
   log/VFS — **لا يُفعَّل في .so إصدار أبداً**.
5. `state_hash` API: `savestates_hash(seed)` عند :1626 + job اختياري دوري عبر gen_interrupt.
6. **قائمة التجميد (لا تُمس):** wire ‏v2، قواعد rings/neutral/DEGRADE، مرساة late-join،
   host frame authority، سياسة DESYNCED الصريحة، سلسلة بوابات viewport والافتراض النائم،
   الاختبارات القائمة (توسعة فقط)، geometriة خطاف GLideN64.

---

## 10) أداء Android والذاكرة

**المسارات الساخنة (موثقة):** انتظار resolve في begin_frame (محبوس؛ F9 أسوأ حالة 3×100ms)،
poll ‏≤64 حزمة، **صفر تخصيص لكل إطار** (session ‏calloc واحد، stack buffers)؛ ترجمة shader —
**الكاش الثنائي per-ROM موجود** ⇒ الذروات مخففة أصلاً؛ ‏GLideNHQ re-upscaling = كلفة ذاكرة/CPU
(config-gated)؛ dynarec arm64 = مسار الأداء الافتراضي.
**ما قد يمس زمن الإطار:** ميزات DBG (watchpoints بتبديل handlers = كلفة لكل وصول؛ التتبع =
سرعة interp) ⇒ **builds تصحيح فقط، لا تُشحن أبداً**؛ تطبيق profiles (كتابة نمط cheat عند
توقيت VI — المحرك يجمّع per-VI سلفاً)؛ تأثيرات PostProcessor (مرور full-screen واحد — رخيص
على GLES3، قابل للقياس على GLES2).
**إطار diagnostics (مقترح، منخفض المخاطر):** بذور موجودة: ‏`Performance.cpp` (عدادات VI/إطار)،
`GET_PERF_INTERFACE`، ‏`SET_FRAME_CALLBACK` (عامل)، عدادات netplay stats (‏rtt/jitter/degraded).
المقترح: ring لكل إطار من {cpu cycles, rsp/rdp counts, renderer ms, shader-compile events,
texture uploads, allocations, net-wait µs} — OFF افتراضياً، تصدير عبر log/VFS، ربط بالمؤشر
إطار (interrupt ‏VI = حد الإطار الطبيعي).
**الآن vs لاحقاً:** الآن = نقطة الـ hash + العدادات + حراس F15/F10 + ‏F8 assert؛ لاحقاً (بعد
قياسات أجهزة) = adaptive delay، ضبط ذاكرة القوامير، تأثيرات GLES2-specific.
**لا benchmarks مختلقة — قياسات الأجهزة مطلوبة.** 【استنتاج: الكاش الثنائي + dynarec يكفيان
للأجهزة المتوسطة؛ غير مثبت】

---

## 11) الأمن والاستقرار — جدول F1–F16

| # | النتيجة | الشدة | التصنيف | الحالة في هذا المستند |
|---|---|---|---|---|
| F1 | ‏SYNC بلا ربط عنوان مصدر | متوسط | Confirmed defect (نقص تحقق) | قائمة — P1 |
| F2 | ‏DEGRADE بلا ربط عنوان مصدر | متوسط | Confirmed defect | قائمة — P1 |
| F3 | لا مصادقة + تسريب MD5 في ANNOUNCE + session_id قابل للتخمين | متوسط-منخفض | Architectural limitation (LAN موثوق) | موثق؛ PSK مستقبلي اختياري |
| F4 | لا rate limiting + PONG لمجهول | منخفض | Potential risk | تحسين اختياري P1 |
| F5 | ‏CRC-16 سلامة لا أمان | — | Acceptable trade-off | موثق |
| F6 | أسماء لاعبين بلا تعقيم في السجل | منخفض | Acceptable (cosmetic) | موثق |
| F7 | أخطاء نقل دائمة صامتة | منخفض | Confirmed defect | قائمة — P1 |
| F8 | عقد 2048 ضمني بلا assert | منخفض | Potential risk | قائمة — P1 |
| F9 | أسوأ انتظار ~3×max_stall/إطار (حتى 6s إذا ضُبط) | متوسط | Architectural limitation (pacing مقصود) | **مراجعة فقط — لا تغيير** (دلالة lockstep) |
| F10 | ‏pak/port switching بلا gating أثناء جلسة | متوسط-منخفض | Potential risk | قائمة — P1 |
| F11 | legacy netplay ميت لكن حاضر | — | Hygiene | تنظيف لاحق (مقصّى من البناء سلفاً) |
| F12 | لا استجابة لتغيرات شبكة Android | متوسط | Architectural limitation | موثق؛ JNI مرافق لاحق |
| F13 | `npgl_get_viewport_target` بلا مستهلك | منخفض | Potential risk | حسم في P2 |
| F14 | توثيق متقادم + فجوة CI (‏viewport_identity.c) | منخفض | Confirmed defect (توثيقي) | P1/P2 |
| **F15** | **cheats بلا حارس netplay ⇒ DESYNC صامت غير قابل للكشف** | **متوسط** | **Confirmed defect** | **قائمة — P1 (إلزامي قبل الأجهزة)** |
| **F16** | **`retro_cheat_set` بلا حدود (فيض stack محتمل)** | منخفض | Confirmed defect | قائمة — P1 |

---

## 12) البدائل المعمارية (A/B/C/D)

| | A. تقطيع أدنى | B. مكتبات مستقلة | **C. منصة قابلة للتوسعة (تدريجي)** | D. إعادة كتابة |
|---|---|---|---|---|
| تنجز | الميزات الحالية بأمان | مكونات معاد استخدامها | **الرؤية كاملة بنواة مستقرة** | "لوح نظيف" |
| حدود | تتعطل الرؤية | adapters تتكاثر | **انضباط مطلوب** | تكلفة هائلة |
| تغيير المصدر | أدنى | متوسط | **تدريجي (شقوق S1-S4)** | شامل |
| مخاطر | منخفضة | متوسطة | **منخفضة-متوسطة (gated)** | قصوى |
| اختبار | الموجود | لكل مكتبة | **مصفوفة per-seam** | إعادة كل شيء |
| أندرويد | ✓ | ✓ | **✓ (static linking مناسب)** | مجهول |
| توافق الألعاب | محفوظ | محفوظ | **محفوظ (OFF افتراضياً)** | مهدد |
| صيانة | منخفضة | متوسطة | **متوسطة** | مرتفعة |

**الاختيار: C بتدرج** — المحاولة الفورية لـ C أو D أخطر؛ A وحدها لا تنجز الرؤية؛ B بدون C
ينقصه عقد النواة المستقر. **الإجابة المباشرة: نعم، الانتقال التدريجي نحو C أسلم.**

---

## 13) خريطة الطريق (P0–P8) — نسخة العمل المعتمدة

- **P0 تحقق المعمارية — منجز بهذا المستند.**
- **P1 stabilization (المهمة الحالية):** ‏F1, F2, F7, F8, F10, F15, F16 + اختبارات عدائية +
  اختبار transport ‏localhost ‏(F8) + توثيق مراجعة F9 (بلا تغيير دلالات lockstep).
  **أصغر تسليم:** الإصلاحات السبعة + الاختبارات خضراء + CI أخضر.
- **P2 حدود التكامل:** `mp_adapter_libretro.h` (alf wrappers بلا تغيير سلوك)؛ نقل globals
  الـ glue إلى context struct (تمهيد multi-instance)؛ حسم F13؛ توثيق عقد الـ threading؛
  تحديث F14 (أرقام README + ‏viewport_identity.c في CI).
- **P3 تحقق netplay على أجهزة حقيقية (نقل مُقدَّم لمسار multiplayer — هو blocker وليس نهاية):**
  جهازان ⇒ ‏Smash ‏(NEGATIVE، بلا تعديل بصري) ⇒ تحقق port mapping/lifecycle ⇒ disconnect/
  reconnect/pause/backgrounding ⇒ 4 لاعبين ⇒ ‏MK64 فقط بعد إثبات الهوية. **أصغر تسليم:**
  سجل runbook في COMPATIBILITY.md.
- **P4 أدوات RE (متوازية — غير مرتبطة بمسار multiplayer):** بناءات DBG (‏-DDBG + تصريف
  src/debugger/) + جسر libretro (عرض/تحرير ذاكرة، watchpoints ‏kseg1، خطوة، decoding) +
  استكشاف تكامل dynarec + Debugger overlay الموجود كقاعدة. **أصغر تسليم:** memory browser +
  watchpoint واحد على جهاز.
- **P5 إطار game profiles:** صيغة موحدة بياناتية + gating ‏MD5/revision + تطبيق عبر بدائل
  cheat.c + استرجاع/عكس + lifecycle (معطّل عند الخروج) — القيم per-game في profiles لا في
  المحاكي. **أصغر تسليم:** profile واحد مع gating وundo.
- **P6 تجريب الجرافيك (نطاق مصغر أولاً):** ‏(1) color grading عبر PostProcessor، ‏(2) shader
  profiles per-game عبر custom.ini + إبطال الكاش، ‏(3) استبدال قوامير عبر TextureCache/packs،
  (4) إضاءة (uniforms حية من gSP.lights)، ‏(5) shader reload آمن، ‏(6) كاميرا/transforms،
  (7) geometry فقط بعد بحث كافٍ. **الافتراضي = الرندرر الأصلي؛ كل شيء optional/reversible.**
- **P7 متقدم:** ‏adaptive delay (host-authoritative)، state hash في تشخيصات netplay، بحث
  watchpoints ‏kseg0/dynarec، أدوات geometry.
- **P8 scripting:** قرار معماري قبل كود — الموصى به: **profiles بياناتية + مقيّد expressions**
  بدلاً من محرك Lua مدمج (سياسة README "strict rules about adding dependencies" + لا OSD +
  سطح هجوم)؛ أي محرك لاحق = sandbox + أذونات صريحة + خارج المسار الساخن.

**تصحيحات الترتيب على المسار الأصلي المقترح:** جهاز P3 يُقدَّم لمسار netplay (blocker)؛ P4
متوازية؛ P5 (الرسوميات) تُصغَّر؛ خطوة stabilize أمنية تُضاف قبل الأجهزة (F15).

---

## 14) متطلبات الاختبار لكل طور

- **P1:** اختبارات حقن عدائية (‏SYNC/DEGRADE من src خاطئ عبر `lb_bus_inject`)، طوفان HELLO،
  transport ‏localhost حقيقي (عقد 2048، ‏EAGAIN)، حارس الغش أثناء جلسة (لا يمكن unit-testing
  بدون libretro harness ⇒ تحقق CI build + مراجعة — يوثق)، حدود سطر الكود (review).
- **P2:** ‏773 الحالية + CI بوابة انحدار؛ لا سلوك جديد ⇒ لا اختبارات جديدة除 existing.
- **P3:** runbook أجهزة (كمون، أحداث DESYNC، multicast، 4 لاعبين، backgrounding).
- **P4:** unit ‏builds DBG (مقارنة interp/dynarec traces)، مصفوفة تغطية watchpoints
  (‏kseg0/kseg1/peripherals).
- **P5:** مدقق profiles (schema + gating + undo restore) + توافق netplay (hash profiles في
  المصافحة — مستقبلاً).
- **P6:** انحدار بصري per-game (أطر A/B)، معدل إصابة كاش الشيدرات، ‏GLES2 fallback.
- **P7/P8:** ‏soak/stress + أدلة runbook.

---

## 15) المخاطر والأسئلة المفتوحة (لا تُحسم من المصدر)

1. سلوك شبكة Android الحقيقية (jitter/hotspot، تصفية multicast/‏IGMP snooping، AP isolation).
2. backgrounding/pause على أجهزة حقيقية (لا JNI hooks؛ ماذا تفعل الواجهة بالمهلة والجلسة؟).
3. cross-device determinism (غير مطلوب لـ lockstep v1؛ شرط أي rollback).
4. أنماط قراءة input الخاصة بالألعاب (متعدد/إطار — آمن بـ immutable served state؛ ‏paks).
5. استقرار الجلسات الطويلة (ساعات) — البنى bounded؛ soak مطلوب.
6. كلفة الانتظار الفعلية على أجهزة ضعيفة (‏F9) — قياس جهاز مطلوب.
7. مستهلك `npgl_get_viewport_target` (F13) — استنتاجي.
8. حساسية توقيت CI (فئة h0) — خُففت؛ المتبقي منخفض.

---

## 16) التوصيات النهائية + الإجابات المباشرة (15 سؤالاً)

1. **هل الرؤية قابلة للتنفيذ في هذا المستودع؟ نعم** — بمعظمها عبر شقوق قائمة (S1-S4) وأصول
   ناضجة (DBG معطل لكنه كامل، cheat engine حي، كاش shader ثنائي، PostProcessor، ‏custom.ini،
   hack bits، TextureCache ‏CRC-keyed).
2. **هل تبقى معظم الميزات مستقلة عن النواة؟ نعم غالباً** — profiles/صيغ/منطق مستقل؛ نقاط الحقن
   فقط تلمس النواة عبر شقوق ضيقة مسماة.
3. **بدون تغييرات نواة:** تصفح الذاكرة (يعمل اليوم)، صيغ profiles، بيانات RE، مخازن
   shader/texture، schemas الـ diagnostics، توسيع netplay (نواته مستقلة أصلاً).
4. **يتطلب داخلي حتماً:** تحرير الذاكرة (انضباط الإبطال)، تتبع dynarec/watchpoints ‏kseg0،
   تسجيلات RSP/RDP، تطبيق shaders/textures، state hash، تطبيق الغش.
5. **بيئة RE موثوقة؟ نعم** — DBG كامل في الشجرة + hooks الـ interpreters + disassembler +
   CoreCompare + Debugger overlay؛ الفجوة الصعبة = ‏kseg0/dynarec watchpoints.
6. **تعديلات per-game بلا جعل المحاكي per-game؟ نعم** — profiles بياناتية + gating ‏MD5/
   revision (انضباط viewport القائم قالب).
7. **أدوات shader/visual كنظام مستقل؟ نعم** — PostProcessor + renderBuffer + config + كاش
   الشيدرات كلها موجودة؛ الـ profiles ملفات.
8. **تجارب الفيزياء العملية؟** فقط كـ "اكتشاف قيم + profiles per-game" — المحاكي لا يعرف
   الدلالات؛ **لا وعد بفيزياء عامة**.
9. **أكثر معمارية قابلية لإعادة الاستخدام = C التدريجية** (نواة مستقرة + شقوق + أنظمة
   مستقلة + adapters رقيقة).
10. **أكبر 3 مخاطر:** (1) فجوة التحقق على أجهزة حقيقية، (2) ‏DESYNC صامت من نمط F15
    (cheats/mods مقابل netplay)، (3) بحث watchpoints ‏kseg0/dynarec.
11. **أول ما يُبنى:** ‏P1 stabilization (F1/F2/F7/F8/F10/F15/F16 + اختبارات) — صغير، آمن،
    يفتح كل شيء بعده.
12. **ما لا يُبنى بعد:** rollback netplay (حالة أحادية 16.79MB — غير مجدٍ بلا hash +
    serialization جزئي + بحث determinism)، Lua مدمج (ضد سياسة الاعتماديات + لا OSD)، أدوات
    geometry/models (بحثي)، تطبيق أندرويد خاص (الواجهة موجودة)، host migration.
13. **ما لا يُمس:** قائمة التجميد (§9.6) + wire ‏v2 + بوابات viewport + الاختبارات القائمة.
14. **ما قد يغير التوصيات:** فشل multicast على أجهزة مستهدفة (⇒ إعادة تصميم اكتشاف)؛ أحداث
    DESYNC متكررة في الاختبار (⇒ تسريع adaptive delay وإعادة نظر rollback)؛ قياسات stall على
    أجهزة ضعيفة (⇒ سقف انتظار إجمالي/إطار)؛ متطلبات شبكة غير موثوقة (⇒ PSK إلزامي)؛ ظهور
    state hash مضغوط (⇒ becomes rollback قابلاً للنقاش).
15. **لو كنت الصيانة لسنوات:** أبني rig التحقق من الأجهزة والـ runbook **أولاً** (أدلة قبل
    ميزات)، أُبقي كل تجريبي OFF افتراضياً ومقيداً بالهوية، أستثمر في الشقوق S1-S4 تدريجياً،
    ولا أساوم أبداً بين مزامنة عاملة وميزة جديدة.

---

## 17) تصنيف الأنظمة (preserve / fix / refactor / extract / plugin / replace / leave)

| النظام | التصنيف |
|---|---|
| Netplay v2 (proto/session) | **Preserve** + fix (F1/F2/F7/F8) — إصلاحات دقة لا refactor |
| UDP transport | **Preserve** + tests (F8 assert، ‏localhost) |
| netplay glue | **Refactor behind stable interface** (P2: ‏context struct بدل globals) |
| Viewport detection/identity/isolation | **Preserve as-is** (نائم، gated، مختبر) — لا تُمس حتى P3/P8 |
| GLideN64 integration | **Preserve** + شقوق additive (PostProcessor params، profile store) |
| CPU emulation (dynarec/interp) | **لا تُمس** (التتبع = شقوق builds تصحيح فقط) |
| RSP/RDP | **لا تُمس** (الفحص = مسجلات عند seams قائمة) |
| Memory/savestate | **Preserve** + نقطة hash additive (P7) |
| Input/controller plugins | **Preserve** (إصلاح F10 = gating فقط) |
| Android integration | **Leave until device testing** (P3)؛ JNI لاحقاً اختياري |
| Build/CI | **Preserve** + إضافات (‏viewport_identity.c في ARM64 list، ‏debug-build job لاحقاً) |
| legacy netplay | **تنظيف** (F11 — مقصى من البناء سلفاً) |
| Debugger (core DBG) | **تفعيل كأصل** (P4) — builds تصحيح فقط |
| Cheat engine | **Preserve + guard** (F15/F16) |
| GLideN64 Debugger overlay / DebugDump / TxDbg / Performance | **Preserve** (أدوات قائمة، تُوسع لاحقاً) |

---

## 18) ما لا يمكن التحقق منه من المصدر وحده

سلوك الأجهزة الحقيقية (multicast/lifecycle/أداء)، ‏cross-device determinism، استقرار الجلسات
الطويلة، الكلفة الفعلية لميزات DBG، سلوك frontend ‏(RetroArch) عند backgrounding، حالة مستهلك
`npgl_get_viewport_target` (F13). كلها في §15 — لا شيء منها يغير التوصيات المعمارية، فقط
توقيتها وضبطها.

---

## ملحق أ — اكتشافات GLideN64 التفصيلية (تحقق مستقل 6 نقاط)

1. ‏**TextureCache** (Textures.cpp/h): مفتاح CRC-64 (`_calculateCRC` ‏:2113)، LRU
   (‏`m_lruTextureLocations` ‏:772-826)، ‏eviction ‏`txCacheSize` (100MB افتراضي، Config.cpp:100)،
   تحميل `_loadFast:1400/_loadAccurate:1607` عبر `init2DTexture` (لا glCompressedTexImage)؛
   bind ‏عبر `activateTexture/activateDummy` (‏Textures.cpp:1878/1941) و`GraphicsDrawer::_updateTextures`
   (‏GraphicsDrawer.cpp:626-640). نقطة الحقن المثلى للاستبدال: بعد CRC (:2113) قبل `_addTexture` (:2147).
2. **استبدال القوامير موجود جزئياً:** HD packs ‏`txfilter_hirestex(crc, ricecrc,…)`
   (‏`_loadHiresTexture:1230/_loadHiresBackground:1002`) بمسار `config.textureFilter.txPath`
   (.zip/.z64) + dump ‏`toggleDumpTex:2051` + hotkeys ‏`hkTexDump/hkHdTexReload` (VI.cpp:107-140).
3. **نظام الشيدرات:** لا ShaderManager؛ ‏`CombinerInfo` (Combiner.h:122-165) + ‏`CombinerKey` ⇒
   ‏`Combiner_Compile` (‏Combiner.cpp:197-274) ⇒ ‏`createCombinerProgram`؛ توليد GLSL بثلاثة مسارات
   (‏GLES2 `#version 100`+mediump ‏:23-37 / GLES3 es ‏:39-52 / desktop core ‏:52)؛ كاش ثنائي on-disk
   per-ROM (‏glsl_ShaderStorage.cpp:29-74، save:125/load:296) بإبطال bitset؛ شيدرات خاصة
   (‏gamma/FXAA/copy — SpecialShadersFactory:951-1005). لا shaderPak.
4. **سلسلة الترجمة:** ‏HLE RSP ⇒ ‏`gfx.processDList` ⇒ ‏`gln64ProcessDList:22` ⇒ ‏`RSP_ProcessDList`
   (RSP.cpp:111) ⇒ `_ProcessDList:32-67` ينفذ `GBI.cmd[RSP.cmd]` (جدول 256 مدخل per-microcode،
   `GBI_SetGBI` ‏GBI.h:543؛ مثال F3DEX2.cpp:181-191)؛ RDP: ‏`RDP_Init:385-431` + `LLEcmd[64]:437` +
   `CmdLength[64]:463` + `RDP_ProcessRDPList:571` + `RDP_Half_1:523`؛ معالجات رقيقة ⇒ `gDP*`
   (‏`RDP_SetTile:103→gDPSetTile:300`).
5. **حالات الإضاءة/المزج متاحة بالكامل عند الرسم:** `gDP.h:137-208` (OtherMode bitfields)،
   ‏`gDP.h:210-230` (combine/fog/blend colors)، ‏`gSP.h:50-146` (‏12 ضوءاً rgb/xyz/attenuation
   :68-77، fog، lookat، rendermode bits)؛ الـ uniforms تُقرأ حياً من `gSP.lights`
   (‏glsl_CombinerProgramUniformFactoryCommon:741-752، fog ‏:195-204)؛ المزج GL-side في
   ‏GraphicsDrawer (‏_legacyBlending:248/_ordinaryBlending:408/setBlendMode:587).
6. **المصفوفات/الكاميرا:** `gSPMatrix` (gSP.cpp:158) ⇒ `gSP.matrix` (‏gSP.h:53-60:
   modelView[32][4][4]، projection[4][4]، combined[4][4])؛ الدمج `_gSPCombineMatrices:55-57`؛
   **التحويل CPU-side** (‏`gSPVertex:989→gSPTransformVector`؛ ‏GL يرى SPVertex بشاشة gSP.h:34-47؛
   صفر نتائج `uProjMatrix`)؛ ‏`gSPViewport:261` ⇒ `gSP.viewport` + observe ‏:300؛ ‏ViewportDetector
   يجمع scissor/color-image/dlist/viewport/كاميرات (FNV-1a على 64B ‏`hash_matrix_fnv:31`، إسناد
   لآخر scissor ‏`recordCameraHash:~190`)؛ ‏`endFrame:225` (من VI.cpp:251) ⇒ `vp_process_frame:328` +
   `vp_identity_observe_views:335`؛ ‏‏`ViewportDetector.h:24` يوثق أنه على نفس خيط
   `RDP_ProcessRDPList`.
7. **Framebuffers/العرض:** `VI_UpdateSize` (VI.cpp:35) يقرأ سجلات VI؛ ‏`VI_UpdateScreen:246` يقرر
   الرسم ⇒ `renderBuffer` (:327/:344)؛ ‏`FrameBufferList::saveBuffer:773`، ‏`RdpUpdate::init:1135`،
   ‏`OverscanBuffer:1328+` (letterbox/overscan config موجود)؛ readback عبر BufferCopy +
   ColorBufferReader (4 تنفيذات حسب القدرات)؛ **presentation effects تعيش بأمان داخل renderBuffer
   قبل copyTexturedRect (:1667) — نفس مكان hook الـ viewport (:1587-1617) — أو كعنصر PostProcessor
   (يُطبق على الـ texture قبل الـ blit :1079-1082)**. الـ hook الموجود يعدل srcCoord/dstCoord فقط
   (قص per-player) ولا يمس البكسلات.
8. **سطح config runtime:** تحميل مرة per-ROM (‏Config_LoadConfig من RomOpen —
   CommonAPIImpl_common.cpp:218)؛ لا `glUpdateConfig`؛ **لكن live-tuning مثبت**: hotkeys كل إطار
   (‏VI.cpp:107) تعدل config حياً (تبديل HD + `textureCache().clear()` ‏:116-124، dump ‏:136)؛
   config يقرأ في مسارات الرسم (‏FrameBuffer.cpp:1650)؛ متغيرات libretro (libretro.c:170-213)؛
   ‏core options V2 ‏(libretro_core_options.h:1810-1828)؛ ‏`GLideN64IniBehaviour` ‏(:1485).
   مقابلات "smoothing/deband": ‏`video.fxaa`، ‏`enableHybridFilter`، dithering ‏(bayer/magic/
   blue-noise — Config.h:48-56,168-190)، ‏`texture.bilinearMode`.
9. **أندرويد/أداء:** GLES2 افتراضي (‏Android.mk:52-56)؛ GLES2 ⇒ `enableFragmentDepthWrite=0`
   (Config_mupenplus.cpp:176-178) + مسارات مقيّدة (opengl_ContextImpl.cpp:46-47,185-190,293,390)؛
   كشف قدرات runtime (‏opengl_GLInfo.cpp:31-45، fallback ‏GLES2)؛ mediump + highp→mediump
   (glsl_SpecialShadersFactory:148-157)؛ سقوف ذاكرة قوامير (‏`txCacheSize` + `txHiresVramLimit`،
   `_checkHdTexLimit` ‏Textures.cpp:781)؛ **قيد إعادة الترجمة:** أي نظام shader-profile جديد
   يجب أن يمر عبر آليات الإبطال/الكاش القائمة وإلا سيترجم كل إطار على GPUs ضعيفة.
10. **أسطح mod قائمة:** ViewportDetector observers (‏gDP.cpp:180,790؛ gSP.cpp:182,198,300؛
    RSP.cpp:122؛ VI.cpp:251) + hook العرض؛ ‏Debugger overlay (‏:1468 + GraphicsDrawer:867)؛
    DebugDump ‏(`gliden64.debug.log` تحت DEBUG_DUMP + `config.debug.dumpMode`)؛ Performance
    (عدادات + OSD ‏`config.onScreenDisplay`)؛ ‏24 hack bits per-game (Config.h:262-286) بعضهما
    per-ROM من custom.ini؛ لا KHR_debug (فقط `isGLError()` ‏استقصائي — OpenGL_mupenplus.cpp:69)؛
    لا شيء داخل GLideN64 يخص الغش (الغش مستوى core).
11. **تقييم الحقن:** ‏(a) color grading ‏**LOW** (‏PostProcessor list + نمط SpecialShadersFactory،
    أو uniforms في شيدر copy — كل العرض يمر بـ copyTexturedRect)؛ (b) per-game shader profiles
    **LOW-MED** (custom.ini موجود؛ override نصي يتطلب إبطال كاش binaries)؛ (c) استبدال قوامير
    **MED** (‏CRC-keying سليم؛ التعامل مع LRU/eviction و`current[2]`)؛ (d) runtime uniforms
    **LOW** (نمط hotkeys/config الحي مثبت؛ إعادة ترابط = MED)؛ (e) geometry **HIGH/R**.

## ملحق ب — أصول نواة غير مستغلة (فرص P4-P7)

1. **DBG subsystem كامل** (‏`src/debugger/`: ‏dbg_debugger/dbg_breakpoints/dbg_decoder/dbg_memory —
   breakpoints بدقة 64KB regions + تبديل handlers، ‏step/runstate، disassembler `r4300_decode_op`،
   ‏**CoreCompare** (أساس كشف desync)، recomp info) — معطل بـ `-DDBG` غير المعرّف؛ تفعيله =
   عمل Makefile + جسر libretro، **ما عدا فجوة kseg0/dynarec** (‏memory_map bypass).
2. **`DebugMemGetPointer` غير محجوب** (api/debugger.c:227) — يعيد مؤشرات rdram/pi/si/vi/ri/ai خام
   حتى بدون DBG؛ و`retro_get_memory_data` يعيد `rdram.dram` مباشرة (libretro.c:2233-2243) ⇒
   **متصفح ذاكرة الـ frontend يعمل اليوم**.
3. **نقطة state hash شبه مجانية:** XXH64 عند savestates.c:1626 (قبل memcpy للصورة المجمعة) +
   xxHash مضمّن (يستخدمه GLideN64: ‏CRC_OPT/TxUtil) + نمط job عبر gen_interrupt قائم.
4. **`-cpucore` core option** ⇒ فرض interpreter runtime (مسار التتبع الدقيق per-instruction).
5. **نمط job/StateChanged** = آلية التنسيق غير المتزامن المثبتة الوحيدة في النواة
   (savestates job + `M64CORE_STATE_*` callbacks) — أي عمليةحقن جديدة يجب أن تمر بنمط مماثل.
6. **M64CMD STATE_LOAD/SAVE stubs** — الـ libretro يتجاوزها بـ `savestates_set_job` مباشرة؛
   ‏SET_FRAME_CALLBACK عامل (‏`g_FrameCallback`) — أساس ربط diagnostics بالإطار.

---

## ملحق ج — جرد مواد التحقيق القابلة للاسترجاع (محلي، غير ملتزمة)

- `.audit_tmp/src/` — الشجرة المصدرية الكاملة (tarball ‏2313 ملف، 65MB) عند HEAD.
- `.audit_tmp/{core,gln64,lr}/` — ملفات مجلبنة مفهرسة + سكربتات جلب.
- `.stress_tmp/` — سجلات إجهاد netplay (‏3200×2 campaign، صفر فشل).
- ملاحظة: هذه مواد محلية للاسترجاع فقط؛ **لا تلتزم في git** (حجم/طبيعة مؤقتة).

*نهاية التقرير — يُحدَّث عند كل طور تنفيذي جديد (انظر docs/ROADMAP.md).*
