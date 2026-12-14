#ifndef KURA_RUNTIME_ABI_H
#define KURA_RUNTIME_ABI_H

#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "djot.h"
#include "frontend/span.h"
#include "frontend/syntax/source.h"
#include "renderer/renderer_abi.h"
#include "runtime/test_suite.h"
#include "test_suite_state.h"

namespace kura::rt {
using kura::TestFlags;

struct KuraValue {
  uint64_t tag;
  uint64_t bits;
};

enum Tag : uint64_t {
  kTagInvalid = 0,
  kTagNone = 1,
  kTagBool = 2,
  kTagInt = 3,
  kTagFloat = 4,
  kTagString = 5,
  kTagColor = 6,
  kTagPx = 7,
  kTagPct = 8,
  kTagFr = 9,
  kTagNode = 10,
  kTagSeq = 11,
  kTagRecord = 12,
  kTagFunction = 13,
  kTagHandle = 14,
  kTagVoid = 15,
  kTagTuple = 16,
};

static constexpr const uint64_t kVariantBit = 1ULL << 63;

// FNV-1a
static inline constexpr auto HashName(const std::string_view name) -> uint64_t {
  uint64_t hash = 14695981039346656037ULL;
  for (const char c : name) {
    hash ^= static_cast<uint8_t>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

static inline constexpr auto VariantTag(const std::string_view name) -> uint64_t {
  return HashName(name) | kVariantBit;
}

static inline constexpr auto IsVariantTag(const uint64_t tag) -> bool {
  return (tag & kVariantBit) != 0;
}

auto Format(const KuraValue& value) -> std::string;

extern TestSuiteState suite_;

// Where the objects a program allocates live. The runtime doesn't take a space with every allocation: the phase of the
// program says. While a `view` runs, what it makes is for one frame, so it goes in the frame's arena, which is reset
// when the next frame begins; while `init` or `update` run, and for anything the host makes, it goes in the model
// space, where most of it is garbage soon and the rest is the model. (A value read from the model can be used by the
// view as it is, but never the other way: see Session::Send, which moves a Message out of the frame.)
enum class Phase {
  kModel,
  kFrame,
  // The program is being loaded: what its top-level bindings make never moves and is never freed, so it goes in the
  // tenured space, with the constants.
  kConstant,
};

void SetPhase(Phase phase);
auto GetPhase() -> Phase;

// Sets the phase for as long as it lives.
class PhaseScope {
 private:
  Phase previous_;

 public:
  explicit PhaseScope(const Phase phase) :
    previous_(GetPhase()) {
    SetPhase(phase);
  }
  ~PhaseScope() {
    SetPhase(previous_);
  }
  PhaseScope(const PhaseScope&) = delete;
  auto operator=(const PhaseScope&) -> PhaseScope& = delete;
};

// A variant from the tag of one (the payload is boxed in the current phase's space), for what makes a Message of a
// variant that something else named, like what is typed into an input.
auto MakeVariantWithTag(uint64_t tag, const KuraValue& payload) -> KuraValue;

// A value that can be kept: everything it reaches that is in the frame's arena is copied into the model space, and the
// rest (the model's, the tenured space's, code) is shared, because it will outlive the frame. A Message made by `view`
// is moved this way before `update` sees it, so that nothing in the model can point into a frame that is reset.
auto MoveOutOfFrame(const KuraValue& value) -> KuraValue;

// The text of a String (or a Color) value: `bits` is its `bits`. It lives as long as the string object.
auto StringView(uint64_t bits) -> std::string_view;

// A variant, which is what a Message is: `MakeVariant("Increment")`, or with a payload,
// `MakeVariant("Set", &five)`. The payload is copied. It is the same value compiled code builds for
// `Increment` or `Set(5)`, so a host can send it to `update`.
auto MakeVariant(std::string_view name, const KuraValue* payload = nullptr) -> KuraValue;

// ── Built-in messages ──
// What the runtime and the host tell a UI about the world around it (see frontend/builtins.h for the types, and
// the MVU guide for how a program asks for them). The host builds them with these, and sends them with
// `Session::Send` like any other Message, or with the Session's `Resized` and `Focused`.
auto MakeInt(int64_t value) -> KuraValue;
auto MakeFloat(double value) -> KuraValue;
auto MakeBool(bool value) -> KuraValue;
// The built-in `Size`: `{ width, height }`, in pixels.
auto MakeSize(double width, double height) -> KuraValue;
// `Resized(Size)`: the viewport is now this big.
auto MakeResized(double width, double height) -> KuraValue;
// `Focused(Bool)`: the UI gained (true) or lost (false) the host's input focus.
auto MakeFocused(bool focused) -> KuraValue;
// Whether `message` is one of the built-in messages.
auto IsBuiltinMessage(const KuraValue& message) -> bool;

// What a place on the screen can mean to the view. Only clicks are routed so far.
enum EventKind : uint64_t {
  kEventClick = 1,
  // The node is a scroll container: the wheel moves its content (see `kura_rt_event_scroll`), and the Message, if
  // it has one, is what it means that the content moved.
  kEventScroll = 2,
  // The node has a tooltip: the message is the String to show, when the pointer has been over it for a while.
  kEventTooltip = 3,
  // The node is an input: the runtime keeps it, as `kura_rt_draw_input` draws it, and the message is the index of the
  // input among the frame's (see runtime_input.h). A click on it gives the input the keyboard.
  kEventInput = 4,
  // The node is a slider: a press on it, and the pointer's moves until it is let go, are where the value is, as a
  // fraction from 0 to 1 along the slider (see `kura_rt_event_slide`). The message is the open variant that
  // `on-change` names, and the fraction is its payload.
  kEventSlide = 5,
  // A click that lands outside of everything registered with the same message: where a menu that is open is dismissed
  // from (see `kura_rt_event_outside`). A menu is the places of its header and of its list, with one message.
  kEventOutside = 6,
};

// The phases of a gesture on a slider, as the host tells them.
enum SlidePhase : int {
  kSlidePress = 0,
  kSlideDrag = 1,
  kSlideRelease = 2,
};

// How far the middle of a slider's thumb is from the ends of the slider, in pixels: half of the thumb. The fraction
// that a slider is at is the pointer's place between those two (the layout has the same thumb: see LayoutPlan).
inline constexpr double kSliderInset = 8.0;

auto MakeString(std::string_view value) -> KuraValue;
}  // namespace kura::rt

// clang-format off
#define KURA_RUNTIME_FUNCTIONS(V) \
  V(kura_rt_panic)                \
  V(kura_rt_print)                \
  V(kura_rt_set_source)           \
  V(kura_rt_expect_tag)           \
  V(kura_rt_register_variant)     \
  V(kura_rt_string_new)           \
  V(kura_rt_string_concat)        \
  V(kura_rt_string_cmp)           \
  V(kura_rt_seq_new)              \
  V(kura_rt_seq_get)              \
  V(kura_rt_coro_alloc)           \
  V(kura_rt_coro_free)            \
  V(kura_rt_coro_suspend)         \
  V(kura_rt_coro_complete)        \
  V(kura_rt_coro_resume_active)   \
  V(kura_rt_coro_cancel_active)   \
  V(kura_rt_cmd_perform)          \
  V(kura_rt_handler_push)         \
  V(kura_rt_handler_set_arm)      \
  V(kura_rt_handler_push_scope)   \
  V(kura_rt_handler_pop)          \
  V(kura_rt_tuple_new)            \
  V(kura_rt_stack_tuple)          \
  V(kura_rt_tuple_get_ptr)        \
  V(kura_rt_tuple_get_bits)       \
  V(kura_rt_tuple_set)            \
  V(kura_rt_tuple_get)            \
  V(kura_rt_vec_from)             \
  V(kura_rt_seq_from_vec)         \
  V(kura_rt_seq_concat)           \
  V(kura_rt_len)                  \
  V(kura_rt_store_index)          \
  V(kura_rt_record_new)           \
  V(kura_rt_record_count)         \
  V(kura_rt_record_set)           \
  V(kura_rt_record_get)           \
  V(kura_rt_record_spread)        \
  V(kura_rt_record_merge)         \
  V(kura_rt_get_dyn)              \
  V(kura_rt_get_safe)             \
  V(kura_rt_node_new)             \
  V(kura_rt_closure_new)          \
  V(kura_rt_closure_capture)      \
  V(kura_rt_closure_get_capture)  \
  V(kura_rt_closure_fn)           \
  V(kura_rt_box)                  \
  V(kura_rt_stack_seq)            \
  V(kura_rt_stack_record)         \
  V(kura_rt_stack_closure)        \
  V(kura_rt_stack_box)            \
  V(kura_rt_unbox)                \
  V(kura_rt_binop)                \
  V(kura_rt_unop)                 \
  V(kura_rt_eq)                   \
  V(kura_rt_sdiv)                 \
  V(kura_rt_srem)                 \
  V(kura_rt_string_join)          \
  V(kura_rt_string_cstr)          \
  V(kura_rt_string_from_cstr)     \
  V(kura_rt_string_from_cstr_opt) \
  V(kura_rt_float_to_string)      \
  V(kura_rt_int_to_string)        \
  V(kura_rt_ffi_overflow)         \
  V(kura_rt_ffi_error)            \
  V(kura_rt_check_renderer)       \
  V(kura_rt_begin_frame)          \
  V(kura_rt_end_frame)            \
  V(kura_rt_fill_rect)            \
  V(kura_rt_paint_box)            \
  V(kura_rt_push_clip)            \
  V(kura_rt_pop_clip)             \
  V(kura_rt_draw_rect)            \
  V(kura_rt_draw_text)            \
  V(kura_rt_draw_input)           \
  V(kura_rt_draw_image)           \
  V(kura_rt_draw_line)            \
  V(kura_rt_viewport_width)       \
  V(kura_rt_viewport_height)      \
  V(kura_rt_layout_set_text)      \
  V(kura_rt_layout_set)           \
  V(kura_rt_layout_run)           \
  V(kura_rt_layout_slot_begin)    \
  V(kura_rt_layout_slot_instance) \
  V(kura_rt_layout_slot_end)      \
  V(kura_rt_layout_rect)          \
  V(kura_rt_register_event)       \
  V(kura_rt_seq_append)           \
  V(kura_rt_seq_get_ptr)          \
  V(kura_rt_seq_get_bits)         \
  V(kura_rt_destroy)              \
  V(kura_rt_record_clone)         \
  V(kura_rt_color_new)            \
  V(kura_rt_color_unbox)          \
  V(kura_rt_view_enter)           \
  V(kura_rt_view_leave)           \
  V(kura_rt_tracy_zone_begin)     \
  V(kura_rt_tracy_zone_end)       \
  V(kura_rt_test_assert)          \
  V(kura_rt_test_fail)            \
  V(kura_rt_test_fail_cmp)        \
  V(kura_rt_test_suite_begin)     \
  V(kura_rt_test_begin)           \
  V(kura_rt_test_end)             \
  V(kura_rt_test_suite_end)       \
  V(kura_rt_test_matches)         \
  V(kura_rt_test_invoke)          \
  V(kura_rt_bench_suite_begin)    \
  V(kura_rt_bench_begin)          \
  V(kura_rt_bench_start)          \
  V(kura_rt_bench_pause)          \
  V(kura_rt_bench_resume)         \
  V(kura_rt_bench_stop)           \
  V(kura_rt_bench_invoke)         \
  V(kura_rt_bench_end)            \
  V(kura_rt_bench_suite_end)      \
  V(kura_rt_string_to_int)        \
  V(kura_rt_string_to_float)      \
  V(kura_rt_init)
// clang-format on

extern "C" {
using kura::rt::KuraValue;

void kura_rt_init();

[[noreturn]] void kura_rt_panic(const char* message);
void kura_rt_print(const char* msg);
void kura_rt_expect_tag(uint64_t tag, uint64_t expected);
void kura_rt_register_variant(uint64_t hash, const char* name);

void* kura_rt_string_new(const char* data, uint64_t length);
void* kura_rt_string_concat(void* a, void* b);
int64_t kura_rt_string_cmp(void* a, void* b);

void* kura_rt_color_new(const float* components, uint64_t model);
void kura_rt_color_unbox(const void* color_obj, uint64_t target_model, float* out);

void kura_rt_stack_tuple(void* memory, const uint64_t count);
void kura_rt_tuple_set(void* tuple_ptr, const uint64_t index, const uint64_t tag, const uint64_t bits);
auto kura_rt_tuple_get(void* tuple_ptr, const uint64_t index) -> KuraValue;
auto kura_rt_tuple_get_bits(void* tuple_ptr, const uint64_t index) -> uint64_t;
auto kura_rt_tuple_get_ptr(void* tuple_ptr, const uint64_t index) -> void*;
void* kura_rt_tuple_new(const uint64_t count);

void* kura_rt_seq_new(uint64_t capacity);
KuraValue kura_rt_seq_get(void* seq, int64_t index);
// Geometry from a list: `lanes` is 2 for a Vec2, 3 for a Vec3 and 4 for a Rect, and `out` is that many floats.
// The value is a list of exactly that many numbers, all Int or all Float; anything else is a panic.
void kura_rt_vec_from(uint64_t tag, uint64_t bits, uint64_t lanes, float* out);
// And back: geometry as a value of any type is a list of its floats, `lanes` of them from `values`.
void* kura_rt_seq_from_vec(const float* values, uint64_t lanes);
void* kura_rt_seq_concat(void* a, void* b);

int64_t kura_rt_len(void* object);
void kura_rt_store_index(void* object, int64_t index, uint64_t tag, uint64_t bits);
void kura_rt_destroy(void* ptr);
void* kura_rt_record_clone(void* src_ptr);

int64_t kura_rt_string_to_int(void* ptr);
double kura_rt_string_to_float(void* ptr);

void kura_rt_set_source(const kura::syntax::SourceFile* source);

// ── rendering ──────────────────────────────────────────────────────────────
// The draw calls compiled code makes. They forward to the renderer the host gave this thread (see
// kura_rt_set_renderer), so the runtime knows nothing about which renderer that is.
//
// A draw call's arguments are what compiled code has: coordinates are the bit patterns of f64s,
// and the color is a packed RGBA8 (0xRRGGBBAA). The status the renderer returns is kept, and
// `kura_rt_check_renderer` panics if the last draw call failed (debug builds emit a call to it
// after every draw call).
void kura_rt_check_renderer();
void kura_rt_begin_frame(uint32_t width, uint32_t height);
void kura_rt_end_frame();
void kura_rt_fill_rect(const KuraRect* rect, const KuraColor* color);
// A box: the rect ed with `fill`, with a border of `border_width` inside its edge and corners
// rounded by `radius`, both in pixels, all with `opacity` (0 to 1) multiplied into their alpha. Colors are 0xRRGGBBAA.
// It is made of the renderer's `_rect`s, a row of the rounded part at a time, so it has hard edges.
void kura_rt_paint_box(const KuraRect* rect, const KuraColor*, const KuraColor* border_color,
                       uint64_t border_width_bits, uint64_t radius_bits, uint64_t opacity_bits);
// What is drawn until `pop_clip` stays inside the rect.
void kura_rt_push_clip(const KuraRect* rect);
void kura_rt_pop_clip();

// ── views ──────────────────────────────────────────────────────────────────
// Compiled `init`, `update` and `view` are given the view they run in (a kura::View*, as a hidden last argument that
// Kura code can't name) and run inside it: the runtime parts they call keep what they need in it. `view` may be null,
// for code that wasn't given one.
void kura_rt_view_enter(void* view);
void kura_rt_view_leave();
// How many views are entered, and leaving the innermost until `depth` are: for the test runner, to balance the ones a
// panic jumped out of.
uint64_t kura_rt_view_depth();
void kura_rt_view_unwind(uint64_t depth);

// ── tracing ────────────────────────────────────────────────────────────────
#if defined(KURA_TRACING_ENABLED) && defined(TRACY_ENABLE)
// The zones `kurac --trace` compiles into a program. `srcloc` is a constant the compiler emits, laid out as Tracy's
// `___tracy_source_location_data`. The runtime keeps the zones that are open on the thread, so an end closes the
// innermost one. Without tracing support all of these do nothing (`kura_rt_tracy_enabled` says which it is).
void kura_rt_tracy_zone_begin(const void* srcloc);
void kura_rt_tracy_zone_end();
// A zone whose name is only known at run time: the name is copied. Ended with `kura_rt_tracy_zone_end`.
void kura_rt_tracy_zone_begin_named(const char* name, uint64_t length, uint32_t color);
// How many zones are open on this thread, and closing the innermost ones until `depth` are: for the test runner, to
// balance the zones that a panic jumped out of.
uint64_t kura_rt_tracy_depth();
void kura_rt_tracy_unwind(uint64_t depth);
int kura_rt_tracy_enabled();
#endif  // KURA_TRACING_ENABLED

void* kura_rt_seq_append(void* seq, uint64_t item_tag, uint64_t item_bits);
void* kura_rt_seq_get_ptr(void* seq, int64_t index);
uint64_t kura_rt_seq_get_bits(void* seq, int64_t index);

// Called by the host, not by compiled code. Sets the renderer this thread draws with; the host
// creates it, owns it and destroys it, and the runtime keeps only a copy of the handle. The
// renderer is thread-local: a thread that draws has to set its own. A NULL `renderer` clears it.
// Returns KURA_RENDERER_ERR_INVALID_ARG, and leaves the current renderer alone, if the ops
// table isn't one this runtime can use.
KuraRendererStatus kura_rt_set_renderer(const KuraRenderer* renderer);
// The renderer set on this thread, or NULL.
const KuraRenderer* kura_rt_get_renderer();
void kura_rt_draw_rect();
// Draws the text node `node` of the layout `table` (see below): its content, in the font and size it was given
// with `kura_rt_layout_set_text`, wrapped to its box and placed in it. `color` is a packed RGBA8.
void kura_rt_draw_text(const void* table, uint64_t count, uint64_t node, const KuraColor* color, uint64_t opacity_bits,
                       uint64_t align);
// Draws the input node `node` of the layout `table`: its text in the font and size it was given with
// `kura_rt_layout_set_text`, or the placeholder (a String, or anything else for none) when that is empty, inside its
// padding and clipped to it; and when the input has the keyboard, its selection and its caret. `message` is what
// `on-input` is, an open variant or None, and `readonly` a Bool: see runtime_input.h.
void kura_rt_draw_input(const void* table, uint64_t count, uint64_t node, const KuraColor* color, uint64_t opacity_bits,
                        uint64_t align, uint64_t placeholder_tag, uint64_t placeholder_bits, uint64_t message_tag,
                        uint64_t message_bits, uint64_t readonly_tag, uint64_t readonly_bits);
// The renderer call under `kura_rt_draw_text`: draws one run of text with the top-left of its box at (x, y).
// `family` is the `font-family`, NULL (or a zero length) for the default font. Not called by compiled code.
void kura_rt_render_text(double x, double y, const char* utf8, uint64_t length, float size, const char* family,
                         uint64_t family_length, const KuraColor* color);
void kura_rt_draw_line(const KuraVec2* start, const KuraVec2* end, const KuraColor* color);
// Draws the picture in the file `source` (a String; anything else draws nothing) in `rect`, made to fit by `fit`
// (DrawImageInstr::Fit), as light as `opacity_bits` (a Float's bits) says. A PNG or a JPEG, read the first time it is
// drawn and kept: a file that can't be read is said so once, on stderr, and draws nothing.
void kura_rt_draw_image(const KuraRect* rect, uint64_t source_tag, uint64_t source_bits, uint64_t fit,
                        uint64_t opacity_bits);
// The renderer call under `kura_rt_draw_image`: draws the `src` of the image, scaled to fill `dst`. A renderer that
// can't (it is older than the ABI that has it) draws nothing.
void kura_rt_render_image(const KuraRect* dst, const KuraImage* image, const KuraRect* src, float opacity);
// ── viewport and layout ────────────────────────────────────────────────────
// The size of the surface a view lays out in and draws into. The host sets it (a window's size, say)
// and a view reads it at the start of every frame, so changing it reflows the next frame. It is
// thread-local like the renderer, and defaults to 1024x1024.
void kura_rt_set_viewport(uint32_t width, uint32_t height);
uint32_t kura_rt_viewport_width();
uint32_t kura_rt_viewport_height();

// Measures text with this thread's renderer, outside of a frame. Returns 0 and sets `width` and
// `height`, or non-zero (and sets nothing) when there is no renderer or it couldn't measure. `family` is as
// for `kura_rt_render_text`.
int kura_rt_measure_text(const char* utf8, uint64_t length, float size, const char* family, uint64_t family_length,
                         float* width, float* height);

// What compiled code lays a view out with. `table` is the constant table of `count` layout nodes
// (layout/layout.h) that the compiler emitted for one DOM tree; it also keys the layout state kept
// for that tree on this thread, so the tree is only laid out again when something it depends on
// changed: a text, or the viewport.
//
// `set_text` gives a text node its content, font size and font family (the family's bytes, NULL for the default
// font); `run` lays the tree out if it needs it;
// `get` reads a node's box back (component 0, 1, 2, 3 is x, y, width, height).
void kura_rt_layout_set_text(const void* table, uint64_t count, uint64_t node, void* text, double size,
                             const char* family, uint64_t family_length);
// `set` changes a node's style property (a layout::Property) to a value known only at run time.
void kura_rt_layout_set(const void* table, uint64_t count, uint64_t node, uint64_t property, uint64_t tag,
                        uint64_t bits);
void kura_rt_layout_run(const void* table, uint64_t count);
// Forgets everything the runtime kept of the layouts on this thread: the texts, the instances and how far each
// container is scrolled. A table is known by its address, and a program that is unloaded gives its addresses to
// the next, so the program does this when it goes.
void kura_rt_layout_reset();
// A dynamic hole is a `slot` node of a table. `slot_begin` starts its list of instances over, `slot_instance` makes
// the next one (a copy of the template table `instance`, or the one that was there last time if it is the same table)
// and makes the template's table mean that instance until the next call, and `slot_end` drops the instances that
// weren't made. Setting, drawing and reading boxes through a template's table works on its instance.
void kura_rt_layout_slot_begin(const void* table, uint64_t count, uint64_t slot);
void kura_rt_layout_slot_instance(const void* table, uint64_t count, uint64_t slot, const void* instance,
                                  uint64_t instance_count);
void kura_rt_layout_slot_end(const void* table, uint64_t count, uint64_t slot);
// The box the node `node` of the table was laid out in, as of the last `kura_rt_layout_run`, in the viewport's
// coordinates. A node that isn't there has an empty box at the origin.
void kura_rt_layout_rect(const void* table, uint64_t count, uint64_t node, KuraRect* out);

// A record with room for `capacity` fields: a record is as big as it is made, and a field set past that is an error.
void* kura_rt_record_new(uint64_t capacity);
uint64_t kura_rt_record_count(void* object);
void kura_rt_record_set(void* object, uint64_t hash, const char* name, uint64_t tag, uint64_t bits);
KuraValue kura_rt_record_get(void* object, uint64_t hash);
void kura_rt_record_spread(void* dst, void* src);
void* kura_rt_record_merge(void* a, void* b);
KuraValue kura_rt_get_dyn(uint64_t tag, uint64_t bits, uint64_t hash);
KuraValue kura_rt_get_safe(uint64_t tag, uint64_t bits, uint64_t hash);

void* kura_rt_node_new(const char* kind);

void* kura_rt_closure_new(void* function, uint64_t arity, uint64_t captures);
// Objects in a block of the caller's stack, where the escape analysis found they don't outlive the call: `memory` is
// the block, which the code generator made as big as the object is, and these make it one (a header that says it isn't
// the heap's, and the fixed fields) and zero the rest.
void kura_rt_stack_seq(void* memory, uint64_t capacity);
void kura_rt_stack_record(void* memory, uint64_t capacity);
void kura_rt_stack_closure(void* memory, void* function, uint64_t arity, uint64_t captures);
void kura_rt_stack_box(void* memory, uint64_t tag, uint64_t bits);
void kura_rt_closure_capture(void* closure, uint64_t index, uint64_t tag, uint64_t bits);
KuraValue kura_rt_closure_get_capture(void* closure, uint64_t index);
void* kura_rt_closure_fn(void* closure, uint64_t arguments);
void* kura_rt_box(uint64_t tag, uint64_t bits);
KuraValue kura_rt_unbox(void* box);

KuraValue kura_rt_binop(uint64_t op, uint64_t a_tag, uint64_t a_bits, uint64_t b_tag, uint64_t b_bits);
KuraValue kura_rt_unop(uint64_t op, uint64_t tag, uint64_t bits);
uint64_t kura_rt_eq(uint64_t a_tag, uint64_t a_bits, uint64_t b_tag, uint64_t b_bits);
int64_t kura_rt_sdiv(int64_t a, int64_t b);
int64_t kura_rt_srem(int64_t a, int64_t b);

void* kura_rt_string_join(void* const* parts, const uint64_t count);
const char* kura_rt_string_cstr(void* string);
void* kura_rt_string_from_cstr(const char* data, const char* what);
void* kura_rt_string_from_cstr_opt(const char* data);
[[noreturn]] void kura_rt_ffi_overflow(int64_t value, const char* what);
[[noreturn]] void kura_rt_ffi_error(const char* message);

void kura_rt_test_suite_begin(const uint64_t total, const char* filter, const bool fail_fast,
                              const uint64_t max_name_len);
// `expect` is what the failure of a @should-fail or @should-panic test has to contain, or null.
void kura_rt_test_begin(const char* name, uint32_t flags, const char* expect);
// A failed assertion: where it is (`length` bytes from the line and column), and what it said.
void kura_rt_test_fail(void* file, uint64_t line, uint64_t col, uint64_t length, void* msg);
// One that was a comparison, `op` a BinaryOp, of two tagged values (`lt`/`lb` the tag and bits of the left side).
void kura_rt_test_fail_cmp(void* file, uint64_t line, uint64_t col, uint64_t length, void* msg, uint64_t op,
                           uint64_t lt, uint64_t lb, uint64_t rt, uint64_t rb);
void kura_rt_test_end();
bool kura_rt_test_matches(const char* name, const char* filter);
uint64_t kura_rt_test_suite_end();
void kura_rt_test_invoke(void (*fn)(void));
void kura_rt_test_assert(void);

void kura_rt_bench_suite_begin(uint64_t total, const char* filter);
void kura_rt_bench_begin(const char* name, uint32_t flags);
void kura_rt_bench_start(void* state);
void kura_rt_bench_pause(void* state);
void kura_rt_bench_resume(void* state);
void kura_rt_bench_stop(void* state);
void kura_rt_bench_invoke(uint8_t (*bench_fn)(void*));
void kura_rt_bench_end();
uint64_t kura_rt_bench_suite_end();

void* kura_rt_int_to_string(const int64_t value);
void* kura_rt_float_to_string(const double value);
}

extern "C" {
typedef KuraValue (*KuraSessionGetStateFn)(void* session);
typedef void (*KuraSessionSetStateFn)(void* session, KuraValue next_state);
typedef void (*KuraSessionDispatchFn)(void* session, KuraValue message);

void kura_rt_session_enter(void* session, KuraSessionGetStateFn get_fn, KuraSessionSetStateFn set_fn,
                           KuraSessionDispatchFn dispatch_fn);
void kura_rt_session_leave();
}

extern "C" {
using KuraResumeFn = void (*)(void* frame, const void* resume_val_ptr);
using KuraDropFn = void (*)(void* frame);

typedef struct KuraFrameHeader {
  struct KuraFrameHeader* parent;
  KuraResumeFn resume_fn;
  KuraDropFn drop_fn;
  void* out_slot;
  uint32_t slot_index;
  uint32_t generation;
  uint32_t cancel_tag;
} KuraFrameHeader;

typedef struct KuraContinuation {
  void* runtime;
  uint32_t slot_index;
  uint32_t generation;
} KuraContinuation;

// Host callbacks for `extern cmd` operations
typedef KuraValue (*KuraExternCmdSyncFn)(void* user_data, const KuraValue* args, uint64_t arg_count);
typedef void (*KuraExternCmdAsyncFn)(void* user_data, const KuraValue* args, uint64_t arg_count, KuraContinuation cont);
typedef void (*KuraExternCmdCancelFn)(void* user_data, KuraContinuation cont);

// Host API (called by C++ host / Session)
void kura_rt_register_extern_cmd_sync(uint64_t cmd_hash, uint64_t op_hash, KuraExternCmdSyncFn fn, void* user_data);
void kura_rt_register_extern_cmd_async(uint64_t cmd_hash, uint64_t op_hash, KuraExternCmdAsyncFn fn,
                                       KuraExternCmdCancelFn on_cancel, void* user_data);
void kura_rt_coro_cancel_active();
void kura_rt_coro_tick(double dt_seconds);  // Advances built-in `Timer.sleep` coroutines from `Session::Update(dt)`
void kura_rt_coro_resume(KuraContinuation cont, KuraValue result);
void kura_rt_coro_cancel(KuraContinuation cont);
void kura_rt_coro_cancel_by_tag(uint32_t cancel_tag);
void kura_rt_coro_reset();  // Clears all active coroutines when unloading a module or resetting a test

// Compiler-emitted runtime calls
void* kura_rt_coro_alloc(uint64_t size, KuraResumeFn resume_fn, KuraDropFn drop_fn);
void kura_rt_coro_free(void* frame);
void kura_rt_coro_suspend(void* frame, uint64_t cmd_hash, uint64_t op_hash, bool is_extern, const KuraValue* args,
                          uint64_t arg_count);
void kura_rt_coro_complete(void* frame, uint64_t ret_tag, uint64_t ret_bits);
KuraValue kura_rt_coro_resume_active(uint64_t val_tag, uint64_t val_bits);
KuraValue kura_rt_cmd_perform(uint64_t cmd_hash, uint64_t op_hash, bool is_extern, const KuraValue* args,
                              uint64_t arg_count);
void kura_rt_handler_push(uint64_t cmd_hash, uint64_t arm_count);
void kura_rt_handler_set_arm(uint64_t idx, uint64_t op_hash, void* closure, bool is_co, bool is_tail_resumptive);
void kura_rt_handler_push_scope(uint64_t tag, uint64_t bits);
void kura_rt_handler_pop(bool is_inline);
}

// ── events ─────────────────────────────────────────────────────────────────
// UI => host. A node with an event property (`#button(on-click: Increment)`) tells the runtime, as the
// view draws it, that its box means a Message when that kind of event happens inside it. The runtime keeps
// those places for the frame, in drawing order, and a host asks which one an event landed on. The
// Session in session.h does that, and sends the Message it finds through `update` like any other.
//
// The places belong to the thread that ran the view, like the renderer, and a frame forgets them: a view
// begins its frame with `kura_rt_begin_frame`, which clears them, before it records its own.
// `kura_rt_events_clear` does the same for a host that wants them gone sooner. A Message is valid until the places
// are cleared.
extern "C" {
// Called by compiled code, after layout, with the Message the node's property evaluated to.
void kura_rt_register_event(const void* table, uint64_t count, uint64_t node, uint64_t kind, uint64_t tag,
                            uint64_t bits);
// The registration under it: the place is the rectangle (x, y, width, height), in the coordinates the view
// was drawn in.
void kura_rt_event_add(double x, double y, double width, double height, uint64_t kind, uint64_t tag, uint64_t bits);
void kura_rt_events_clear();
// What is drawn inside a clip can only be hit inside it. The renderer's clips are the ones to follow: see
// `kura_rt_push_clip`, which calls these.
void kura_rt_event_clip_push(double x, double y, double width, double height);
void kura_rt_event_clip_pop();
uint64_t kura_rt_event_count();
// The Message of the last place of `kind` drawn that contains (x, y), which is the topmost one: a parent is
// drawn before its children. Returns 1 and sets `message`, or 0 and sets nothing if there is none.
int kura_rt_event_hit(uint64_t kind, double x, double y, KuraValue* message);

// How a tooltip looks and when it comes: where the host has nothing to say, these are the defaults. Sizes are in
// pixels, the colors are 0xRRGGBBAA, and `delay` is in seconds.
typedef struct KuraTooltipStyle {
  double delay;  // how long the pointer is over something before its tooltip shows
  float font_size;
  float max_width;  // the widest a tooltip is, with its padding: a longer text is wrapped
  float padding_x;
  float padding_y;
  float radius;
  float gap;     // between the node and the tooltip
  float margin;  // the least between the tooltip and the edge of the viewport
  KuraColor background;
  KuraColor color;
} KuraTooltipStyle;

// Host => UI. The pointer is at (x, y), in the coordinates of the frames, or has left the window. What is under
// the pointer when a frame ends is what its tooltip is shown for.
void kura_rt_pointer_moved(double x, double y);
void kura_rt_pointer_left();
// Host => UI. What time it is, in seconds from when the host likes: tooltips show after the pointer has been
// somewhere for a while, and this is how they know. A host that never says gets the system's clock.
void kura_rt_set_time(double seconds);
// Hides the tooltip that is showing, or is about to: a click, or the wheel. It stays hidden until the pointer is
// over another node.
void kura_rt_tooltip_dismiss();
// Whether the pointer is over a tooltip that is not showing yet, because its delay isn't over: a host that draws
// only when something changes has to draw again when it is.
int kura_rt_tooltip_pending();
void kura_rt_tooltip_configure(const KuraTooltipStyle* style);
KuraTooltipStyle kura_rt_tooltip_style();
KuraTooltipStyle kura_rt_tooltip_default_style();
// Forgets what the pointer was over, waiting for, or had hidden. A program that is unloaded does this when it goes.
void kura_rt_tooltip_reset();
// Draws the tooltip the pointer is over, if it is time: the end of a frame does, after everything else.
void kura_rt_tooltip_draw();
// The topmost place of a kind that the point is in, as of the last frame: its box and its message.
int kura_rt_event_topmost(uint64_t kind, double x, double y, KuraRect* box, KuraValue* message);

// UI => host. The wheel (or a drag) moved by (dx, dy) pixels at (x, y), in the coordinates of the last frame, down
// and to the right being positive. The topmost scroll container at that point that can move that way does, by as
// much as it has room for, and the next frame is laid out with its content moved. Returns a bit set:
//   1  something scrolled: the host should render again
//   2  `message` is set, because what scrolled has an `on-scroll`: the host sends it (the Session does that)
// 0 means nothing moved, and the wheel is the host's.
int kura_rt_event_scroll(double x, double y, double dx, double dy, KuraValue* message);
// UI => host. A gesture on a slider. A press (`kSlidePress`) at (x, y), in the coordinates of the last frame, takes the
// topmost slider there, and every move (`kSlideDrag`) after it, wherever the pointer has gone, says where along that
// slider the value is, until it is let go (`kSlideRelease`). Returns a bit set:
//   1  the gesture is a slider's: the host should render again, and not take it for a click or a scroll
//   2  `message` is set: the `on-change` variant, with the fraction (0 to 1, a Float) as its payload
// 0 means no slider is under the press, or none is held.
int kura_rt_event_slide(int phase, double x, double y, KuraValue* message);
// UI => host. For a click at (x, y): the `index`th message that has places registered for `kEventOutside`, in the order
// they were first registered, and whether the click is outside of all the places of that message. Returns
//   0  there is no such message: `index` is past the last
//   1  the click is outside of all of its places: `message` is set
//   2  it is inside one of them
// A host asks for 0, 1, 2 ... until it gets 0, and sends the messages that it gets 1 for.
int kura_rt_event_outside(double x, double y, uint64_t index, KuraValue* message);
// The containers a frame's drawing registered, forgotten with the places.
void kura_rt_scrollers_clear();
}

#endif  // KURA_RUNTIME_ABI_H
