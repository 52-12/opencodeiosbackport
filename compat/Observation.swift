// Minimal Observation framework replacement for iOS 16.1.
//
// libswiftObservation.dylib does not exist below iOS 17, but the app imports
// these symbols for its @Observable types (93 conformances). The registrar
// here keeps the real layout (one strong class reference, see
// stdlib/public/Observation/Sources/Observation/ObservationRegistrar.swift)
// but tracking is a no-op: access/willSet/didSet do nothing and
// withMutation just runs the mutation. SwiftUI's observation-driven view
// updates therefore won't fire for @Observable state on iOS 16.1.
//
// Build (on the macOS runner or device swiftc):
//   swiftc -target arm64-apple-ios16.0 -emit-library -module-name Observation \
//     -Xlinker -install_name -Xlinker @executable_path/Frameworks/libswiftObservation.dylib \
//     -o libswiftObservation.dylib compat/Observation.swift

public protocol Observable {}

public struct ObservationRegistrar: Sendable {
  private final class Extent: @unchecked Sendable {
    init() {}
  }
  private var extent = Extent()

  public init() {}

  public func access<Subject: Observable, Member>(
      _ subject: Subject,
      keyPath: KeyPath<Subject, Member>
  ) {}

  public func willSet<Subject: Observable, Member>(
      _ subject: Subject,
      keyPath: KeyPath<Subject, Member>
  ) {}

  public func didSet<Subject: Observable, Member>(
      _ subject: Subject,
      keyPath: KeyPath<Subject, Member>
  ) {}

  public func withMutation<Subject: Observable, Member, T>(
    of subject: Subject,
    keyPath: KeyPath<Subject, Member>,
    _ mutation: () throws -> T
  ) rethrows -> T {
    return try mutation()
  }
}

public func withObservationTracking<T>(
  _ apply: () -> T,
  onChange: @autoclosure () -> @Sendable () -> Void
) -> T {
  return apply()
}
