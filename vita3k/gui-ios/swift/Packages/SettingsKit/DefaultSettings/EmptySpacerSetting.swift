//
//  EmptySpacerSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 17/12/2026.
//

import Foundation

public struct EmptySpacerSetting : Hashable & Identifiable & Sendable {
    public let id = UUID()
    
    public let key: String
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: EmptySpacerSetting, rhs: EmptySpacerSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(key: String) {
        self.key = key
    }
}
