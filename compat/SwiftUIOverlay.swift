// SwiftUIOverlay.swift — subset of post-iOS-16.1 SwiftUI API surface the
// OpenCode 1.0.2 binary imports but iOS 16.1's SwiftUI lacks
// (DebugReplaceableView, LazyState, Bindable, onChange(of:initial:),
// _Task{Value}Modifier2, Text.foregroundStyle, Glass*, glassEffect*,
// AnyTransition.init + Transition types, ContentUnavailableView,
// scrollEdgeEffect*). See work/notes/swiftui-overlay.md for the
// per-symbol analysis (mangling decode, layout risks, priorities).
//
// BUILD — only against the iOS 16.1 SDK (or the device swiftc 5.9.2 +
// 16.1 SDK). Against a modern (iOS 17+) SDK these declarations collide
// with the SDK's own LazyState/Bindable/etc.
//
//   # 1. build the Observation overlay first (provides module Observation):
//   swiftc -target arm64-apple-ios16.0 -isysroot $SDK16 -emit-library \
//     -module-name Observation -emit-module-path .overlay-modules/Observation.swiftmodule \
//     -Xlinker -install_name -Xlinker @executable_path/Frameworks/libswiftObservation.dylib \
//     -o .overlay-modules/libswiftObservation.dylib compat/Observation.swift
//   # 2. this file:
//   swiftc -target arm64-apple-ios16.0 -isysroot $SDK16 -emit-library \
//     -swift-version 5 \
//     -module-name SwiftUIOverlay -module-abi-name SwiftUI \
//     -I .overlay-modules \
//     -Xlinker -install_name -Xlinker @executable_path/Frameworks/libswiftSwiftUI.dylib \
//     -o libswiftSwiftUI.dylib compat/SwiftUIOverlay.swift
//
// -module-abi-name SwiftUI (the same trick Apple's SwiftUICore uses) is
// load-bearing: this module is named SwiftUIOverlay so it may
// `import SwiftUI` (a module cannot import itself), while every symbol
// it defines mangles under module SwiftUI — exactly the names in
// work/missing.json. patch.py must additionally load-command this dylib
// and rebind the symbol set listed in work/notes/swiftui-overlay.md §5.
//
// Semantics are deliberately lossy approximations (identity/no-op
// modifiers, thunk materialised in update(), styles degraded to
// materials/primary colour). Where a symbol could not be reproduced
// from Swift, this file says so and the report gives the asm-thunk
// alternative. UNVERIFIED items are marked TODO(nm-verify): after
// building, diff `nm -g libswiftSwiftUI.dylib` against missing.json —
// a symbol only counts as fixed when the export name matches exactly.

import Foundation

@_silgen_name("compat_probeQword")
func compat_probeQword(_ base: UnsafeRawPointer, _ off: Int64,
                       _ d0: UnsafeMutablePointer<UInt64>,
                       _ vs: UnsafeMutablePointer<UInt64>) -> UInt64

@_silgen_name("compat_isStorageObj")
func compat_isStorageObj(_ cand: UnsafeRawPointer,
                         _ base: UnsafeRawPointer) -> Int32

private func _lazyLog(_ s: String) {
    let path = (NSTemporaryDirectory() as NSString).appendingPathComponent("lazy.log")
    let data = Data((s + "\n").utf8)
    if let h = FileHandle(forWritingAtPath: path) {
        h.seekToEndOfFile()
        h.write(data)
        h.closeFile()
    } else {
        try? data.write(to: URL(fileURLWithPath: path), options: .atomic)
    }
}

import Observation // our compat/Observation.swift module (-I above); iOS 16.1 SDK has none
import Symbols // our compat/Symbols.swift module (-I above); iOS 16.1 SDK has none
import SwiftUI // the real iOS 16.1 SwiftUI — View, Binding, Text, DynamicProperty, ...

private struct _SwiftUIOverlayNoOpModifier: ViewModifier {
    func body(content: Content) -> some View { content }
}

// MARK: - DebugReplaceableView (iOS 26, @_typeEraser for View)
//
// $s7SwiftUI20DebugReplaceableViewV8_erasingACx_tcAA0E0RzlufC
//   internal init<V: View>(_erasing view: V)
// $s7SwiftUI20DebugReplaceableViewVAA0E0AAMc   DebugReplaceableView: View
// $s7SwiftUI20DebugReplaceableViewVMa / VMn
//
// Real shape (OpenSwiftUI/MySwiftUICore): non-generic struct holding one
// strong class reference (`storage: DebugReplaceableViewStorageBase`),
// conforming to View + PrimitiveView + internal DynamicView. We cannot
// (and need not) conform to PrimitiveView/DynamicView from the 16.1 SDK:
// the imported conformance is only View (Mc above), and the default
// View._makeView implementation runs `body`, which we implement by
// erasing the child to AnyView (a real 16.1 PrimitiveView). Layout is
// one word and self-consistent: every access goes through this init,
// our metadata (VMa/VMn rebound) and the View witness table.

public struct DebugReplaceableView: View {
    let storage: DebugReplaceableViewStorageBase

    public init<V: View>(_erasing view: V) {
        if let replaceable = view as? DebugReplaceableView {
            storage = replaceable.storage
        } else {
            storage = DebugReplaceableViewStorage(view: view)
        }
    }

    public init<V: View>(erasing view: V) {
        self.init(_erasing: view)
    }

    public var body: AnyView {
        // touchlog488 (debugreplaceable.md S5.1): raw-word guard --
        // read storage word WITHOUT retaining; corrupt copies from
        // generic parents carry garbage (0x43) that faults in
        // swift_retain before any check could run. Fall back blank.
        let raw = withUnsafeBytes(of: self) { buf in
            buf.loadUnaligned(as: UInt.self)
        }
        guard raw != 0, raw & 0x7 == 0, raw >= 0x1_0000 else {
            // touchlog510: include caller stack (origin of corrupt copies)
            let syms = Thread.callStackSymbols
            let top = syms.prefix(6).joined(separator: " | ")
            // touchlog554: neighbour words around &self (AG buffer layout)
            var neigh = ""
            let baseMeta556 = unsafeBitCast(
                DebugReplaceableViewStorageBase.self, to: UInt.self)
            withUnsafePointer(to: self) { base in
                let rawPtr = UnsafeRawPointer(base)
                for off in stride(from: -64, through: 56, by: 8) {
                    var d0: UInt64 = 0
                    var vs: UInt64 = 0
                    let w = compat_probeQword(rawPtr, Int64(off), &d0, &vs)
                    var isSto = 0
                    if w >= 0x1_0000 && w & 7 == 0 {
                        isSto = Int(compat_isStorageObj(
                            UnsafeRawPointer(bitPattern: w)!,
                            UnsafeRawPointer(bitPattern: baseMeta556)!))
                    }
                    neigh += String(w, radix: 16) + "/" + String(d0, radix: 16) + "/" + String(vs, radix: 16) + "/" + String(isSto) + " "
                }
            }
            _lazyLog("[DRV] bogus storage word=\(String(raw, radix: 16)) neigh=\(neigh) stack=\(top)")
            return AnyView(EmptyView())
        }
        return storage.makeAnyView()
    }
}

class DebugReplaceableViewStorageBase {
    func makeAnyView() -> AnyView { AnyView(EmptyView()) }
}

final class DebugReplaceableViewStorage<Content: View>: DebugReplaceableViewStorageBase {
    let view: Content
    // Cached once: returning a fresh AnyView box per body evaluation
    // churns child subgraph identity every pass, so gesture recognizers
    // installed for buttons inside never persist (taps dead). A stable
    // box lets AG reuse the child subgraph across evaluations.
    let anyView: AnyView
    init(view: Content) {
        self.view = view
        self.anyView = AnyView(view)
    }
    override func makeAnyView() -> AnyView { anyView }
}

// MARK: - LazyState<Value> (iOS 17+; @State macro storage since Swift 6.2)
//
// $s7SwiftUI9LazyStateV12wrappedValueACyxGxyXA_tcfC
//   init(wrappedValue: @autoclosure @escaping () -> Value)
// $s7SwiftUI9LazyStateV12wrappedValuexvg / xvs   wrappedValue get/set
// $s7SwiftUI9LazyStateV14projectedValueAA7BindingVyxGvg
// $s7SwiftUI9LazyStateV7StorageO5valueyAEyx_GxcAGmlFWC
//   Storage.value case accessor — see _overlayStorageValueCaseAccessor()
// $s7SwiftUI9LazyStateV7StorageOMa / OMn, $s7SwiftUI9LazyStateVMa / VMn
//
// Layout: _storage enum (as real) + a system State<Value> materialised on
// first update(). The app only reaches LazyState through the functions
// below (no inlined layout access observed), so internal layout freedom
// exists. Backing by system State gives real StoredLocation signalling:
// mutations invalidate AttributeGraph (a plain box wrote silently and the
// whole UI appeared dead — taps fired but nothing ever re-rendered).
// Known divergence vs real LazyState: parent recreation of the owning
// view value re-runs update() on a fresh copy whose _state is nil, so the
// thunk is re-evaluated and state resets instead of being reused.

@propertyWrapper
@frozen
public struct LazyState<Value>: DynamicProperty {
    @usableFromInline
    enum Storage {
        case thunk(() -> Value)
        case value(Value)

        @usableFromInline
        var value: Value {
            switch self {
            case let .thunk(thunk): return thunk()
            case let .value(value): return value
            }
        }
    }

    @usableFromInline
    var _storage: Storage

    // touchlog459 R2-A tick-box (research-backport-patterns §2d):
    // system State<UInt64> tick subscribed on read; setter bumps the
    // SYNCED tick copy held in the box (shared StoredLocation handle),
    // so stale struct copies still signal. update() only syncs the
    // handle — never calls _tick.update() (deadlock, see v1 note).
    @usableFromInline
    final class _LocationBox: @unchecked Sendable {
        var value: Value
        var tick: State<UInt64>!
        init(_ value: Value) { self.value = value }
    }

    @usableFromInline
    var _location: _LocationBox? = nil

    @usableFromInline
    var _tick: State<UInt64> = State(initialValue: 0)

    public init(wrappedValue thunk: @autoclosure @escaping () -> Value) {
        _storage = .thunk(thunk)
        _location = nil
    }

    public var wrappedValue: Value {
        get {
            _ = _tick // touchlog459: read subscribes (AG invalidation on tick bump)
            if let _location { return _location.value }
            return _storage.value
        }
        nonmutating set {
            _lazyLog("[LazyState] set hasBox=\(_location != nil)")
            _location?.value = newValue
            _bumpTick459()
        }
    }

    // touchlog459: bump via synced tick copy in box (shared location).
    @usableFromInline
    func _bumpTick459() {
        guard let box = _location, box.tick != nil else { return }
        var t = box.tick!
        t.wrappedValue &+= 1
    }

    public var projectedValue: Binding<Value> {
        if let _location {
            return Binding(
                get: { _location.value },
                set: { newValue in
                    _location.value = newValue
                    if let tk = _location.tick {
                        var t = tk
                        t.wrappedValue &+= 1
                    }
                })
        }
        return Binding.constant(wrappedValue)
    }

    public mutating func update() {
        if _location == nil {
            _lazyLog("[LazyState] update materialize size=\(MemoryLayout<LazyState<Value>>.size)")
            _location = _LocationBox(_storage.value)
        }
        _location?.tick = _tick // touchlog459: sync handle only (no _tick.update())
    }

    // TODO(nm-verify): referencing the .value case as a function is meant
    // to force emission of the `...StorageO5value...mFWC` case accessor
    // the app imports. If `nm` shows no such export, add an asm thunk in
    // compat/thunks.S (report §3.2) — do not delete this helper.
    @usableFromInline
    func _overlayStorageValueCaseAccessor() -> (Value) -> Storage {
        Storage.value
    }
}

extension LazyState where Value: ExpressibleByNilLiteral {
    public init() {
        self.init(wrappedValue: nil)
    }
}

// MARK: - Bindable<Value> (iOS 17)
//
// $s7SwiftUI8BindableV12wrappedValuexvg            stored wrappedValue get
// $s7SwiftUI8BindableV14projectedValueACyxGvg      projectedValue get
// $s7SwiftUI8BindableVAARlzC11Observation10ObservableRzlE12wrappedValueACyxGx_tcfC
//   extension where Value: AnyObject, Value: Observable { init(wrappedValue:) }
// $s7SwiftUI8BindableVAARlzC11Observation10ObservableRzlEyACyxGxcfC
//   extension where Value: AnyObject, Value: Observable { init(_:) }
// $s7SwiftUI8BindableVAARlzClE13dynamicMemberAA7BindingVyqd__Gs24ReferenceWritableKeyPathCyxqd__G_tcluig
//   extension where Value: AnyObject {
//     subscript<Subject>(dynamicMember: ReferenceWritableKeyPath<Value, Subject>) -> Binding<Subject> }
// $s7SwiftUI8BindableVMa / VMn
//
// The unavailable unconstrained init(wrappedValue:) in the real decl
// emits no symbol and is intentionally not reproduced. Since our
// Observation overlay's Observable is a no-op protocol, the constrained
// inits simply store the object; wrappedValue returns it unchanged
// (one-word layout, same as real). projectedValue returns self, per spec.

@dynamicMemberLookup
@propertyWrapper
public struct Bindable<Value> {
    public var wrappedValue: Value

    public var projectedValue: Bindable<Value> { self }

    public init(wrappedValue: Value) {
        self.wrappedValue = wrappedValue
    }

    // NOTE: no init(projectedValue:) here — the real decl marks the
    // unconstrained form @available(*, unavailable) (emits no symbol);
    // the Observable-constrained form is in the extension below.
}

extension Bindable where Value: AnyObject {
    public subscript<Subject>(dynamicMember keyPath: ReferenceWritableKeyPath<Value, Subject>) -> Binding<Subject> {
        Binding(
            get: { wrappedValue[keyPath: keyPath] },
            set: { wrappedValue[keyPath: keyPath] = $0 }
        )
    }
}

extension Bindable where Value: AnyObject, Value: Observable {
    public init(wrappedValue: Value) {
        self.wrappedValue = wrappedValue
    }

    public init(_ wrappedValue: Value) {
        self.wrappedValue = wrappedValue
    }

    public init(projectedValue: Bindable<Value>) {
        self.wrappedValue = projectedValue.wrappedValue
    }
}

// MARK: - View.onChange(of:initial:) / Scene.onChange(of:initial:) (iOS 17)
//
// $s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lF (+QOMQ)
//   func onChange<V: Equatable>(of: V, initial: Bool, _: (V, V) -> Void) -> some View
// $s7SwiftUI4ViewPAAE8onChange2of7initial_Qrqd___SbyyctSQRd__lF (+QOMQ)
//   func onChange<V: Equatable>(of: V, initial: Bool, _: () -> Void) -> some View
// $s7SwiftUI5ScenePAAE8onChange2of7initial_Qrqd___Sbyqd___qd__tctSQRd__lF (+QOMQ)
//   func onChange<V: Equatable>(of: V, initial: Bool, _: (V, V) -> Void) -> some Scene
// (16.1 already has onChange(of:perform:) with a one-parameter action;
// that is what the modifier below is built on.)

extension View {
    public func onChange<V>(
        of value: V,
        initial: Bool = false,
        _ action: @escaping (_ oldValue: V, _ newValue: V) -> Void
    ) -> some View where V: Equatable {
        modifier(
            _SwiftUIOverlayOnChangeModifier(value: value, action: action, initial: initial)
        )
    }

    public func onChange<V>(
        of value: V,
        initial: Bool = false,
        _ action: @escaping () -> Void
    ) -> some View where V: Equatable {
        modifier(
            _SwiftUIOverlayOnChangeModifier(
                value: value,
                action: { _, _ in action() },
                initial: initial
            )
        )
    }
}

extension Scene {
    // Identity: the scene value passes through unchanged, so scenePhase
    // handling in OpenCodeApp.body is lost on 16.1 (acceptable for
    // bring-up; see report §3.4). Some future build could wrap with a
    // scene modifier once one exists in the 16.1 SDK.
    public func onChange<V>(
        of value: V,
        initial: Bool = false,
        _ action: @escaping (_ oldValue: V, _ newValue: V) -> Void
    ) -> some Scene where V: Equatable {
        self
    }

    public func onChange<V>(
        of value: V,
        initial: Bool = false,
        _ action: @escaping () -> Void
    ) -> some Scene where V: Equatable {
        self
    }
}

private struct _SwiftUIOverlayOnChangeModifier<Value: Equatable>: ViewModifier {
    var value: Value
    var action: (Value, Value) -> Void
    var initial: Bool

    @State private var previous: Value?
    @State private var appeared = false

    func body(content: Content) -> some View {
        content
            .onAppear {
                guard !appeared else { return }
                appeared = true
                previous = value
                if initial { action(value, value) }
            }
            .onChange(of: value) { newValue in
                if let previous { action(previous, newValue) }
                previous = newValue
            }
    }
}

// MARK: - _TaskModifier2 / _TaskValueModifier2 (very recent SwiftUI)
//
// $s7SwiftUI14_TaskModifier2V4name18executorPreference8priority6actionACSS_Sch_pSgScPyyYaYAcntcfC
//   init(name: String, executorPreference: (any TaskExecutor)?,
//        priority: TaskPriority, action: sending @escaping @isolated(any) () async -> Void)
// $s7SwiftUI19_TaskValueModifier2V2id4name18executorPreference8priority6actionACyxGx_SSSch_pSgScPyyYaYAcntcfC
//   init(id: Value, name: String, executorPreference: (any TaskExecutor)?,
//        priority: TaskPriority, action: sending @escaping @isolated(any) () async -> Void)
// $s7SwiftUI14_TaskModifier2VAA12ViewModifierAAMc
// $s7SwiftUI19_TaskValueModifier2VyxGAA12ViewModifierAAMc
// $s7SwiftUI14_TaskModifier2VMa/VMn, _TaskValueModifier2 VMa/VMn
//
// The action type (@isolated(any), sending), TaskExecutor and the
// Equatable constraint *on the type* (required for the init mangling —
// a where-clause on the init would mangle differently) need a Swift 6.x
// compiler. With device swiftc 5.9.2 this whole section is compiled
// out and the report's asm-thunk fallback (§3.4) applies instead.
// Field order follows the reconstructed SDK layout (MySwiftUI):
// action, priority, (id), name, taskExecutor. All access is through
// this init + our ViewModifier body, so layout is self-consistent.
// We conform to plain ViewModifier (body-based); the real types are
// PrimitiveViewModifiers, but the only conformance the app imports is
// ViewModifier (Mc above), dispatched by 16.1's .modifier() path.

#if compiler(>=6.0)

typealias _SwiftUITaskAction = @isolated(any) () async -> Void

public struct _TaskModifier2: ViewModifier {
    var action: _SwiftUITaskAction
    var priority: TaskPriority
    var name: String
    var taskExecutor: (any TaskExecutor)?

    public init(
        name: String,
        executorPreference taskExecutor: (any TaskExecutor)?,
        priority: TaskPriority,
        action: sending @escaping _SwiftUITaskAction
    ) {
        self.name = name
        self.taskExecutor = taskExecutor
        self.priority = priority
        self.action = action
    }

    public func body(content: Content) -> some View {
        content.modifier(_TaskModifier2Inner(base: self))
    }
}

private struct _TaskModifier2Inner: ViewModifier {
    var base: _TaskModifier2
    @State private var task: Task<Void, Never>?

    func body(content: Content) -> some View {
        content
            .onAppear {
                guard task == nil else { return }
                let action = base.action
                let priority = base.priority
                task = Task.detached(priority: priority) { await action() }
            }
            .onDisappear {
                task?.cancel()
                task = nil
            }
    }
}

public struct _TaskValueModifier2<Value: Equatable>: ViewModifier {
    var action: _SwiftUITaskAction
    var priority: TaskPriority
    var id: Value
    var name: String
    var taskExecutor: (any TaskExecutor)?

    public init(
        id: Value,
        name: String,
        executorPreference taskExecutor: (any TaskExecutor)?,
        priority: TaskPriority,
        action: sending @escaping _SwiftUITaskAction
    ) {
        self.id = id
        self.name = name
        self.taskExecutor = taskExecutor
        self.priority = priority
        self.action = action
    }

    public func body(content: Content) -> some View {
        content.modifier(_TaskValueModifier2Inner(base: self))
    }
}

private struct _TaskValueModifier2Inner<Value: Equatable>: ViewModifier {
    var base: _TaskValueModifier2<Value>
    @State private var task: Task<Void, Never>?
    @State private var taskID: Value?

    func body(content: Content) -> some View {
        content
            .onAppear {
                guard task == nil else { return }
                start()
            }
            .onDisappear {
                task?.cancel()
                task = nil
                taskID = nil
            }
            .onChange(of: base.id) { newID in
                guard taskID != newID else { return }
                task?.cancel()
                start()
            }
    }

    private func start() {
        let action = base.action
        let priority = base.priority
        taskID = base.id
        task = Task.detached(priority: priority) { await action() }
    }
}

#endif // compiler(>=6.0)

// MARK: - Text.foregroundStyle (iOS 17+; 16.1 Text only has foregroundColor)
//
// $s7SwiftUI4TextV15foregroundStyleyACxAA05ShapeE0RzlF
//   func foregroundStyle<S: ShapeStyle>(_ style: S) -> Text
// 112 app call sites. Colour fidelity: Color arguments are forwarded
// exactly via foregroundColor; every other ShapeStyle (gradients,
// HierarchicalShapeStyle, materials) degrades to .primary. Text is the
// real 16.1 type and foregroundColor returns it, so layout is exact.

extension Text {
    public func foregroundStyle<S>(_ style: S) -> Text where S: ShapeStyle {
        if S.self == Color.self {
            return foregroundColor(unsafeBitCast(style, to: Color.self))
        }
        return foregroundColor(.primary)
    }
}

// MARK: - Glass & Liquid Glass chrome (iOS 26)
//
// $s7SwiftUI5GlassV7regularACvgZ / V8identityACvgZ   static var get
// $s7SwiftUI5GlassV11interactiveyACSbF              func interactive(Bool) -> Glass
// $s7SwiftUI5GlassV4tintyAcA5ColorVSgF             func tint(Color?) -> Glass
// $s7SwiftUI5GlassVMa / VMn
// $s7SwiftUI16GlassButtonStyleVACycfC              init()
// $s7SwiftUI16GlassButtonStyleVAA09PrimitivedE0AAMc  : PrimitiveButtonStyle
// $s7SwiftUI25GlassProminentButtonStyleVACycfC / ...Mc / Ma / Mn (same)
// $s7SwiftUI4ViewPAAE11glassEffect_2inQrAA5GlassV_qd__tAA5ShapeRd__lF (+QOMQ)
//   func glassEffect(_: Glass = .regular, in: some Shape) -> some View
// $s7SwiftUI4ViewPAAE13glassEffectID_2inQrqd__Sg_AA9NamespaceV0F0VtSHRd__s8SendableRd__lF (+QOMQ)
//   func glassEffectID(_: (some Hashable & Sendable)?, in: Namespace.ID) -> some View
// $s7SwiftUI4ViewPAAE16glassEffectUnion2id9namespaceQrqd__Sg_AA9NamespaceV2IDVtSHRd__lF (+QOMQ)
//   func glassEffectUnion(id: (some Hashable & Sendable)?, namespace: Namespace.ID) -> some View
// $s7SwiftUI4ViewPAAE21glassEffectTransitionyQrAA05GlasseF0VF (+QOMQ)
//   func glassEffectTransition(_: GlassEffectTransition) -> some View
// $s7SwiftUI20GlassEffectContainerV7spacing7contentACyxG12CoreGraphics7CGFloatVSg_xyXEtcfC
//   init(spacing: CGFloat?, @ViewBuilder content: () -> Content)
// $s7SwiftUI20GlassEffectContainerVyxGAA4ViewAAMc / VMn
// $s7SwiftUI21GlassEffectTransitionV11materializeACvgZ / V15matchedGeometryACvgZ / VMa
//
// GlassButtonStyle stores one Glass (mirrors the documented
// init(_ glass: Glass)); GlassProminentButtonStyle stores one too for
// symmetry. The extra init(_:) on GlassButtonStyle is not imported by
// the app (the .glass factory is @_alwaysEmitIntoClient and calls
// init() — which is imported) but is kept for completeness.
// Layout: Glass is only ever constructed by these getters/inits and
// passed through our identity modifiers / makeBody, and 16.1 SwiftUI
// has no Glass code of its own, so our size is self-consistent via our
// metadata. Residual risk: if any @_alwaysEmitIntoClient inline copy
// in the app writes Glass/GlassButtonStyle fields at fixed offsets —
// resilient-struct access goes through metadata, so this should hold;
// flagged in the report (§3.6).

public struct Glass: Equatable, Sendable {
    var _kind: UInt8 = 0 // 0 regular, 1 identity, 2 clear
    var _tint: Color? = nil
    var _interactive: Bool = false

    public init() {}

    public static var regular: Glass { Glass() }
    public static var identity: Glass {
        var glass = Glass(); glass._kind = 1; return glass
    }
    public static var clear: Glass {
        var glass = Glass(); glass._kind = 2; return glass
    }

    public func interactive(_ isEnabled: Bool = true) -> Glass {
        var glass = self; glass._interactive = isEnabled; return glass
    }

    public func tint(_ color: Color?) -> Glass {
        var glass = self; glass._tint = color; return glass
    }
}

public struct GlassButtonStyle: PrimitiveButtonStyle {
    var _glass: Glass = .regular

    public init() {}
    public init(_ glass: Glass) { _glass = glass }

    public func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
            .background(.ultraThinMaterial, in: Capsule())
    }
}

public struct GlassProminentButtonStyle: PrimitiveButtonStyle {
    var _glass: Glass = .regular

    public init() {}

    public func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .foregroundColor(.white)
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
            .background(Capsule().fill(Color.accentColor.opacity(0.9)))
    }
}

public struct GlassEffectTransition {
    public init() {}
    public static var materialize: GlassEffectTransition { GlassEffectTransition() }
    public static var matchedGeometry: GlassEffectTransition { GlassEffectTransition() }
    public static var identity: GlassEffectTransition { GlassEffectTransition() }
}

public struct GlassEffectContainer<Content>: View where Content: View {
    var _spacing: CGFloat?
    var _content: () -> Content

    public init(spacing: CGFloat? = nil, @ViewBuilder content: @escaping () -> Content) {
        _spacing = spacing
        _content = content
    }

    public var body: Content { _content() }
}

extension View {
    public func glassEffect<S>(_ glass: Glass = .regular, in shape: S) -> some View where S: Shape {
        modifier(_SwiftUIOverlayNoOpModifier())
    }

    public func glassEffectID<ID>(_ id: ID?, in namespace: Namespace.ID) -> some View
        where ID: Hashable, ID: Sendable
    {
        modifier(_SwiftUIOverlayNoOpModifier())
    }

    public func glassEffectUnion<ID>(id: ID?, namespace: Namespace.ID) -> some View
        where ID: Hashable
    {
        modifier(_SwiftUIOverlayNoOpModifier())
    }

    public func glassEffectTransition(_ transition: GlassEffectTransition) -> some View {
        modifier(_SwiftUIOverlayNoOpModifier())
    }
}

// MARK: - Transition protocol, AnyTransition.init, Opacity/Identity
//
// $s7SwiftUI13AnyTransitionVyACxcAA0D0RzlufC
//   init<T: Transition>(_ transition: T)   (on the real 16.1 AnyTransition)
// $s7SwiftUI10TransitionMp                 protocol descriptor
// $s7SwiftUI17OpacityTransitionVACycfC / VMa / VAA0D0AAMc
// $s7SwiftUI18IdentityTransitionVACycfC / VMa / VAA0D0AAMc
// $s7SwiftUI15TransitionPhaseO10isIdentitySbvg / O2eeoiySbAC_ACtFZ
// $s7SwiftUI22PlaceholderContentViewVMn / VyxGAA0E0AAMc
// $s7SwiftUI10TransitionPAAE10propertiesAA0C10PropertiesVvgZ (default, bonus)
// $s7SwiftUI10TransitionP012_makeContentC010transitionyAA01_c1_eC0Vz_tFTq (bonus)
//
// 16.1 has no Transition protocol at all (it is an iOS 17 API), so this
// module defines its own — mangling under abi-name SwiftUI gives the
// names above, and patch.py rebinds the app's TransitionMp etc. to us.
// The protocol needs only the requirements the app actually imports
// dispatchers for; our _Transition_ContentTransition is a 16-byte
// placeholder (real layout: operation/result enums — TODO if any
// 16.1-path code ever calls through it; none should: 16.1 applies
// transitions only via AnyTransition boxes).
// AnyTransition.init returns the REAL 16.1 .opacity/.identity values
// (never constructs our own box), so 16.1 transition machinery sees a
// genuine AnyTransition. Custom app transitions degrade to .identity.
// NOTE: verified against the 16.1 SDK interface — it declares no
// AnyTransition init, so this extension does not redeclare anything.
// If a future SDK build rejects it, fall back to the asm identity
// thunk sketched in the report (§4.2).

public struct PlaceholderContentView<Content>: View {
    public init() {}
    public var body: some View { EmptyView() }
}

public struct _Transition_ContentTransition {
    public var _operation: UInt64 = 0
    public var _result: UInt64 = 0
    public init() {}
}

public struct TransitionProperties: Sendable {
    public var hasMotion: Bool
    public init(hasMotion: Bool = true) { self.hasMotion = hasMotion }
}

public enum TransitionPhase: Equatable, Sendable {
    case willAppear
    case identity
    case didDisappear

    public var isIdentity: Bool { self == .identity }
}

public protocol Transition {
    associatedtype Body: View
    @ViewBuilder func body(content: Content, phase: TransitionPhase) -> Body
    static var properties: TransitionProperties { get }
    func _makeContentTransition(transition: inout _Transition_ContentTransition)
    typealias Content = PlaceholderContentView<Self>
}

extension Transition {
    public static var properties: TransitionProperties { TransitionProperties() }
    public func _makeContentTransition(transition: inout _Transition_ContentTransition) {}
}

public struct IdentityTransition: Transition {
    public init() {}
    public func body(content: Content, phase: TransitionPhase) -> Content { content }
}

public struct OpacityTransition: Transition {
    public init() {}
    public func body(content: Content, phase: TransitionPhase) -> some View {
        content.opacity(phase.isIdentity ? 1.0 : 0.0)
    }
}

extension AnyTransition {
    public init<T>(_ transition: T) where T: Transition {
        if T.self == OpacityTransition.self {
            self = .opacity
        } else {
            self = .identity
        }
    }
}

// MARK: - ContentUnavailableView (iOS 17)
//
// $s7SwiftUI22ContentUnavailableViewV5label11description7actionsACyxq_q0_GxyXE_q_yXEq0_yXEtcfC
//   init(@ViewBuilder label: () -> Label,
//        @ViewBuilder description: () -> Description,
//        @ViewBuilder actions: () -> Actions)     [closures called in init,
//                                                  results stored — XE noescape]
// $s7SwiftUI22ContentUnavailableViewVyxq_q0_GAA0E0AAMc   : View
// $s7SwiftUI22ContentUnavailableViewVMn
// $s7SwiftUI22ContentUnavailableViewVA2A06SearchdC0V5LabelVRszAE11DescriptionVRs_AE7ActionsVRs0_rlE6search4textACyAgiKGSS_tFZ
//   extension where Label == SearchUnavailableContent.Label,
//     Description == SearchUnavailableContent.Description,
//     Actions == SearchUnavailableContent.Actions
//   static func search(text: String) -> ContentUnavailableView<...> (concrete)
// $s7SwiftUI22ContentUnavailableViewVA2A5LabelVyAA4TextVAA5ImageVGRszAGSgRs_AA05EmptyE0VRs0_rlE_06systemH011descriptionACyAjkMGAA18LocalizedStringKeyV_SSAKtcfC
//   extension where Label == Label<Text, Image>, Description == Text,
//     Actions == EmptyView
//   init(_: LocalizedStringKey, systemImage: String, description: Text)
// $s7SwiftUI22ContentUnavailableViewVA2A5LabelVyAA4TextVAA5ImageVGRszAGSgRs_AA05EmptyE0VRs0_rlE_06systemH011descriptionACyAjkMGqd___SSAKtcSyRd__lufC
//   extension where Label == Label<Text, Image>, Actions == EmptyView
//   init<D: View>(_: LocalizedStringKey, systemImage: String, description: D)
//     where Description == D
// $s7SwiftUI22ContentUnavailableViewVMn (above)
//
// TODO(nm-verify): the last three signatures were decoded by hand (no
// demangler available at design time); the `AGSg` requirement in the
// two convenience inits did not fully resolve (report §3.8). Verify
// exports with nm; for the two non-generic functions
// @_silgen_name("<exact mangled name>") is the fallback (report §3.8, §4.4).
// Body renders the three subviews in a VStack (real type lays them out
// centred with spacing) — EmptyView degradation is not needed.

public struct ContentUnavailableView<Label, Description, Actions>: View
    where Label: View, Description: View, Actions: View
{
    var _label: Label
    var _description: Description
    var _actions: Actions

    public init(
        @ViewBuilder label: () -> Label,
        @ViewBuilder description: () -> Description,
        @ViewBuilder actions: () -> Actions
    ) {
        _label = label()
        _description = description()
        _actions = actions()
    }

    public var body: some View {
        VStack {
            _label
            _description
            _actions
        }
    }
}

public struct SearchUnavailableContent {
    public struct Label: View {
        public init() {}
        public var body: some View { EmptyView() }
    }
    public struct Description: View {
        public init() {}
        public var body: some View { EmptyView() }
    }
    public struct Actions: View {
        public init() {}
        public var body: some View { EmptyView() }
    }
}

extension ContentUnavailableView
    where Label == SearchUnavailableContent.Label,
          Description == SearchUnavailableContent.Description,
          Actions == SearchUnavailableContent.Actions
{
    public static func search(text: String)
        -> ContentUnavailableView<
            SearchUnavailableContent.Label,
            SearchUnavailableContent.Description,
            SearchUnavailableContent.Actions
        >
    {
        ContentUnavailableView(
            label: { SearchUnavailableContent.Label() },
            description: { SearchUnavailableContent.Description() },
            actions: { SearchUnavailableContent.Actions() }
        )
    }
}

extension ContentUnavailableView
    where Label == SwiftUI.Label<Text, Image>, Description == Text?, Actions == EmptyView
{
    // touchlog171 (FP-2): app mangling requires Description == Optional<Text>
    public init(_ title: LocalizedStringKey, systemImage name: String, description: Text?) {
        _label = SwiftUI.Label(title, systemImage: name)
        _description = description
        _actions = EmptyView()
    }
}

extension ContentUnavailableView
    where Label == SwiftUI.Label<Text, Image>, Actions == EmptyView
{
    public init<D: View>(
        _ title: LocalizedStringKey,
        systemImage name: String,
        description: D
    ) where Description == D {
        _label = SwiftUI.Label(title, systemImage: name)
        _description = description
        _actions = EmptyView()
    }
}

// touchlog171 (FP-2/FP-3 nm-alignment): the app imports requirement
// thunks whose manglings encode Text.Proxy/Text.Layout as primary-
// nested types; ours (extension-declared) mangle with an extension
// infix. Nothing on 16.1 dispatches these requirements — provide the
// exact app-side symbols as never-called silgen forwarders so binding
// + conformance completion succeed.
// touchlog171 (FP-2): generic-D convenience init forges the app's
// exact mangling (constraint-encoding differs from our decl); body
// forwards to the built generic init above (identical ABI).
@_silgen_name("_$s7SwiftUI22ContentUnavailableViewVA2A5LabelVyAA4TextVAA5ImageVGRszAGSgRs_AA05EmptyE0VRs0_rlE_06systemH011descriptionACyAjkMGqd___SSAKtcSyRd__lufC")
public func _cuvGenericInitForged<D: View>(
    _ title: LocalizedStringKey,
    systemImage name: String,
    description: D
) -> ContentUnavailableView<SwiftUI.Label<Text, Image>, D, EmptyView> {
    return ContentUnavailableView(title, systemImage: name, description: description)
}

@_silgen_name("_$s7SwiftUI12TextRendererP12sizeThatFits8proposal4textSo6CGSizeVAA16ProposedViewSizeV_AA0C5ProxyVtFTq")
public func _forgedTextRendererSizeThatFitsTq() {}

@_silgen_name("_$s7SwiftUI12TextRendererP4draw6layout2inyAA0C0V6LayoutV_AA15GraphicsContextVztFTq")
public func _forgedTextRendererDrawTq() {}

// MARK: - TextRenderer (iOS 18+, FP-3)
//
// Requirement manglings (app imports, missing.json):
//   $s7SwiftUI12TextRendererMp
//   $s7SwiftUI12TextRendererP12sizeThatFits8proposal4textSo6CGSizeVAA16ProposedViewSizeV_AA0C5ProxyVtFTq
//   $s7SwiftUI12TextRendererP14displayPaddingAA10EdgeInsetsVvgTq
//   $s7SwiftUI12TextRendererP4draw6layout2inyAA0C0V6LayoutV_AA15GraphicsContextVztFTq
//   $s7SwiftUI12TextRendererPAA10AnimatableTb
//   $s7SwiftUI25_TextRendererViewModifierVMa / VMn / Mc
// Token declarations: 16.1 never dispatches draw/sizeThatFits; the
// protocol descriptor + modifier meta only need to exist with exact
// requirement shapes so conformance completion doesn't deref null.

public protocol TextRenderer: Animatable {
    func sizeThatFits(proposal: ProposedViewSize, text: Text.Proxy) -> CGSize
    var displayPadding: EdgeInsets { get }
    func draw(layout: Text.Layout, in context: inout GraphicsContext)
}

extension Text {
    public struct Proxy {}
    public struct Layout {}
}

public struct _TextRendererViewModifier<Renderer: TextRenderer>: ViewModifier {
    public var renderer: Renderer

    public init(renderer: Renderer) {
        self.renderer = renderer
    }

    public func body(content: Content) -> some View {
        content
    }
}

extension View {
    public func textRenderer(_ renderer: some TextRenderer) -> some View {
        modifier(_TextRendererViewModifier(renderer: renderer))
    }
}

// MARK: - Scroll edge effects (iOS 26)
//
// $s7SwiftUI4ViewPAAE21scrollEdgeEffectStyle_3forQrAA06ScrollefG0VSg_AA0E0O3SetVtF (+QOMQ)
//   func scrollEdgeEffectStyle(_: ScrollEdgeEffectStyle?, for: Edge.Set) -> some View
// $s7SwiftUI4ViewPAAE22scrollEdgeEffectHidden_3forQrSb_AA0E0O3SetVtF (+QOMQ)
//   func scrollEdgeEffectHidden(_: Bool, for: Edge.Set) -> some View
// $s7SwiftUI21ScrollEdgeEffectStyleV4hardACvgZ / V4softACvgZ   static var get
// $s7SwiftUI21ScrollEdgeEffectStyleVMa / VMn
// Role enum order (automatic, hard, soft) follows the reconstructed
// SDK declaration; the value is only ever stored into our identity
// modifiers, never read by 16.1 code.

public struct ScrollEdgeEffectStyle: Hashable, Sendable {
    enum Role: UInt8 {
        case automatic
        case hard
        case soft
    }

    var _role: Role = .automatic

    public static var automatic: ScrollEdgeEffectStyle { ScrollEdgeEffectStyle() }
    public static var hard: ScrollEdgeEffectStyle {
        var style = ScrollEdgeEffectStyle(); style._role = .hard; return style
    }
    public static var soft: ScrollEdgeEffectStyle {
        var style = ScrollEdgeEffectStyle(); style._role = .soft; return style
    }
}

extension View {
    public func scrollEdgeEffectStyle(_ style: ScrollEdgeEffectStyle?, for edges: Edge.Set) -> some View {
        modifier(_SwiftUIOverlayNoOpModifier())
    }

    public func scrollEdgeEffectHidden(_ hidden: Bool = true, for edges: Edge.Set = .all) -> some View {
        modifier(_SwiftUIOverlayNoOpModifier())
    }
}

// MARK: - ContentTransition.symbolEffect (iOS 26, Symbols)
//
// $s7SwiftUI17ContentTransitionV12symbolEffect_7optionsACx_7Symbols06SymbolF7OptionsVtAF0cdiF0RzAF0iF0RzlFZ
//   static func ContentTransition.symbolEffect<A: SymbolEffect>(
//       _: A, options: SymbolEffectOptions) -> ContentTransition
// 16.1's ContentTransition is non-generic; identity is a safe degraded value
// (symbol effects simply don't animate on iOS 16.1).

extension ContentTransition {
    public static func symbolEffect<A>(_ effect: A, options: SymbolEffectOptions = .default) -> ContentTransition
        where A: ContentTransitionSymbolEffect, A: SymbolEffect {
        _ = effect
        _ = options
        return .identity
    }
}
