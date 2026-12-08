// Minimal Symbols framework replacement for iOS 16.1 (iOS 17+).
// Only the types the app imports are provided, with layout sufficient for
// pass-through to symbolEffect modifiers (identity/no-op on 16.1).

public struct SymbolEffectConfiguration {
  public init() {}
}

public protocol SymbolEffect {
  var configuration: SymbolEffectConfiguration { get }
}

extension SymbolEffect {
  public var configuration: SymbolEffectConfiguration {
    SymbolEffectConfiguration()
  }
}

public protocol ContentTransitionSymbolEffect {}

public struct SymbolEffectOptions: Equatable, Hashable, Sendable {
  public var speed: Double = 1.0
  public var _repeatCount: Int = 0

  public init() {}

  public static var `default`: SymbolEffectOptions = SymbolEffectOptions()

  public static var repeating: SymbolEffectOptions {
    var o = SymbolEffectOptions()
    o._repeatCount = -1
    return o
  }

  public func speed(_ speed: Double) -> SymbolEffectOptions {
    var o = self
    o.speed = speed
    return o
  }

  public static func speed(_ speed: Double) -> SymbolEffectOptions {
    SymbolEffectOptions().speed(speed)
  }
}

public struct RotateSymbolEffect: SymbolEffect {
  public init() {}
}

public struct ReplaceSymbolEffect: SymbolEffect {
  public init() {}
}

public struct VariableColorSymbolEffect: SymbolEffect {
  public init() {}
  public var iterative: VariableColorSymbolEffect { self }
}
