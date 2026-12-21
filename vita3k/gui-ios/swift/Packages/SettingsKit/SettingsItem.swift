//
//  SettingsItem.swift
//  SettingsKit
//
//  Created by Jarrod Norwell on 18/12/2026.
//

import Foundation
import UIKit

public enum SettingsItem : Hashable & Identifiable & Sendable {
    public var id: String {
        switch self {
        // case .empty(let setting):
        //     setting.key
        case .filePicker(let setting):
            setting.key
        case .boolean(let setting):
            setting.key
        case .double(let setting):
            setting.key
        case .float(let setting):
            setting.key
        case .integer(let setting):
            setting.key
        case .string(let setting):
            setting.key
        case .segmented(let setting):
            setting.key
        case .selection(let setting):
            setting.key
        case .tap(let setting):
            setting.key
        }
    }
    
    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    public static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.id == rhs.id
    }
    
    // case empty(EmptySpacerSetting)
    case filePicker(FilePickerSetting)
    
    case boolean(BooleanSetting)
    
    case double(InputDoubleSetting)
    case float(InputFloatSetting)
    case integer(InputIntegerSetting)
    case string(InputStringSetting)
    
    case segmented(SegmentedSetting)
    case selection(SelectionSetting)
    
    case tap(TapSetting)
    
    public var supportsInput: Bool {
        switch self {
        case .double(_),
                .float(_),
                .integer(_),
                .string(_):
            true
        default:
            false
        }
    }
}
