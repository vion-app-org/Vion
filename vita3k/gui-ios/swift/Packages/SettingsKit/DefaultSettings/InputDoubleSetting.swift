//
//  InputDoubleSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 17/12/2026.
//

import Foundation

public struct InputDoubleSetting : Hashable & Identifiable & Sendable {
    public let id = UUID()
    
    public var enabled: Bool
    public let min, max: Double
    public var value: Double
    public let key, title: String
    public var description, secondaryTitle: String?
    public var delegate: any SettingsDelegate?
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: InputDoubleSetting, rhs: InputDoubleSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(enabled: Bool = true, min: Double, max: Double, value: Double, key: String, title: String, description: String? = nil, secondaryTitle: String? = nil, delegate: any SettingsDelegate? = nil) {
        self.enabled = enabled
        self.min = min
        self.max = max
        self.value = value
        self.key = key
        self.title = title
        self.description = description
        self.secondaryTitle = secondaryTitle
        self.delegate = delegate
    }
}
