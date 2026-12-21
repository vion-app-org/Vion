//
//  InputStringSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 17/12/2026.
//

import Foundation

public struct InputStringSetting : Hashable & Identifiable & Sendable {
    public let id = UUID()
    
    public var enabled: Bool
    public var value: String?
    public let key, title: String
    public var description, secondaryTitle: String?
    public var delegate: any SettingsDelegate?
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: InputStringSetting, rhs: InputStringSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(enabled: Bool = true, value: String? = nil, key: String, title: String, description: String? = nil, secondaryTitle: String? = nil, delegate: any SettingsDelegate? = nil) {
        self.enabled = enabled
        self.value = value
        self.key = key
        self.title = title
        self.description = description
        self.secondaryTitle = secondaryTitle
        self.delegate = delegate
    }
}
