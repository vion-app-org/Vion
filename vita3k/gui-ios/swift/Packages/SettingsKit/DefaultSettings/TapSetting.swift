//
//  TapSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 19/12/2026.
//

import UIKit

public struct TapSetting : Hashable & Identifiable, @unchecked Sendable {
    public enum Style {
        case inverted, normal
    }
    
    public let id = UUID()
    
    public var color: UIColor
    public let controller: UIViewController
    public var enabled: Bool
    public var handler: (UIViewController) -> Void
    public let key: String
    public var title: String
    public let style: Style
    public var delegate: any SettingsDelegate?
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: TapSetting, rhs: TapSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(color: UIColor = .tintColor, controller: UIViewController, enabled: Bool = true, handler: @escaping (UIViewController) -> Void, key: String, title: String, style: Style = .normal, delegate: any SettingsDelegate? = nil) {
        self.color = color
        self.controller = controller
        self.enabled = enabled
        self.handler = handler
        self.key = key
        self.title = title
        self.style = style
        self.delegate = delegate
    }
}
