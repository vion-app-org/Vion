//
//  FilePickerSetting.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 18/12/2026.
//

import Foundation
import UIKit

public struct FilePickerSetting : Hashable & Identifiable & Sendable {
    public let id = UUID()
    
    public let color: UIColor
    public let controller: UIViewController
    public var enabled: Bool
    public let key, title: String
    public var value: String?
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: FilePickerSetting, rhs: FilePickerSetting) -> Bool {
        lhs.id == rhs.id
    }
    
    public init(color: UIColor = .tintColor, controller: UIViewController, enabled: Bool = true, key: String, title: String, value: String? = nil) {
        self.color = color
        self.controller = controller
        self.enabled = enabled
        self.key = key
        self.title = title
        self.value = value
    }
}
