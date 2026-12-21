//
//  SelectionSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 17/12/2026.
//

import Foundation

public struct SelectionSetting : Hashable & Identifiable & Sendable {
    public struct Selection : Hashable & Identifiable & Sendable {
        public let id = UUID()
        
        public let index: Int
        public let title: String
        
        public func hash(into hasher: inout Hasher) {
            hasher.combine(id)
        }
        
        public static func == (lhs: Selection, rhs: Selection) -> Bool {
            lhs.id == rhs.id
        }
        
        public init(index: Int, title: String) {
            self.index = index
            self.title = title
        }
    }
    
    public let id = UUID()
    
    public var enabled: Bool
    public var values: [Selection]
    public var value: Int?
    public let key, title: String
    public var description, secondaryTitle: String?
    public var delegate: any SettingsDelegate?
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: SelectionSetting, rhs: SelectionSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(enabled: Bool = true, values: [Selection], value: Int? = nil, key: String, title: String, description: String? = nil, secondaryTitle: String? = nil, delegate: any SettingsDelegate? = nil) {
        self.enabled = enabled
        self.values = values
        self.value = value
        self.key = key
        self.title = title
        self.description = description
        self.secondaryTitle = secondaryTitle
        self.delegate = delegate
    }
}
