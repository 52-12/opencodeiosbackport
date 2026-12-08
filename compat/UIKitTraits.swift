// Minimal iOS 17 trait-system replacement for iOS 16.1, built with
// -module-abi-name UIKit so symbols mangle as UIKit.* (same trick as the
// SwiftUI overlay). Only inert stand-ins: trait overrides do nothing on
// 16.1, which matches "no overrides applied" semantics for Theme code.

import UIKit
import ObjectiveC

public protocol UITraitDefinition {
  associatedtype Value
  static var name: String { get }
  static var identifier: String { get }
  static var defaultValue: Self.Value { get }
  static var _defaultValueRepresentsUnspecified: Bool { get }
  static var affectsColorAppearance: Bool { get }
  static var _isPrivate: Bool { get }
}

extension UITraitDefinition {
  public static var name: String { "" }
  public static var identifier: String { "" }
  public static var _defaultValueRepresentsUnspecified: Bool { false }
  public static var affectsColorAppearance: Bool { false }
  public static var _isPrivate: Bool { false }
}

public protocol UIMutableTraits {}

public struct UITraitOverrides: UIMutableTraits {
  public init() {}

  public mutating func remove(_ definition: (any UITraitDefinition).Type) {}

  public func contains(_ definition: (any UITraitDefinition).Type) -> Bool { false }
}

// MARK: - UIView / UIViewController.traitOverrides (iOS 17)
//
// _$sSo6UIViewC5UIKitE14traitOverridesAC07UITraitD0V{v,g,s}
// _$sSo16UIViewControllerC5UIKitE14traitOverridesAC07UITraitE0V{v,g,s}
// Stored via associated objects; default empty overrides.

private final class _TraitOverridesBox {
  var value: UITraitOverrides
  init(_ value: UITraitOverrides) { self.value = value }
}

private var _traitOverridesKey: UInt8 = 0

extension UIView {
  public var traitOverrides: UITraitOverrides {
    get {
      if let box = objc_getAssociatedObject(self, &_traitOverridesKey) as? _TraitOverridesBox {
        return box.value
      }
      return UITraitOverrides()
    }
    set {
      objc_setAssociatedObject(self, &_traitOverridesKey, _TraitOverridesBox(newValue), .OBJC_ASSOCIATION_RETAIN_NONATOMIC)
    }
  }
}

extension UIViewController {
  public var traitOverrides: UITraitOverrides {
    get {
      if let box = objc_getAssociatedObject(self, &_traitOverridesKey) as? _TraitOverridesBox {
        return box.value
      }
      return UITraitOverrides()
    }
    set {
      objc_setAssociatedObject(self, &_traitOverridesKey, _TraitOverridesBox(newValue), .OBJC_ASSOCIATION_RETAIN_NONATOMIC)
    }
  }
}
