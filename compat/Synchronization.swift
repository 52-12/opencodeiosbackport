// Minimal Synchronization framework replacement for iOS 16.1.
//
// libswiftSynchronization.dylib does not exist below iOS 18, but the app
// imports metadata symbols for Mutex/_Cell/Atomic (locking itself is
// inlined into client code by the 6.2 compiler, which accesses the lock
// word at offset 0 and the value at alignUp(4, align(Value))). Layout here
// mirrors upstream: _Cell { _lock: UInt32, _value: Value }, Mutex { _cell }.
// See work/notes/runtime-risks.md (Synchronization section).

public struct _Cell<Value> {
  public var _lock: UInt32 = 0
  public var _value: Value
  public init(_ value: Value) { _value = value }
}

public struct Mutex<Value> {
  public var _cell: _Cell<Value>
  public init(_ initialValue: Value) { _cell = _Cell(initialValue) }
}

public struct Atomic<Value> {
  public var _value: Value?
  public init(_ value: Value) { _value = value }
}
