//
//  SettingsDelegate.swift
//  SettingsKit
//
//  Created by Jarrod Norwell on 14/1/2025.
//

import Foundation

public nonisolated protocol SettingsDelegate : Hashable & Identifiable & Sendable {
    nonisolated var id: UUID { get }
    
    nonisolated func didChange(boolean setting: BooleanSetting, with newValue: Bool, at index: IndexPath)
    nonisolated func didChange(inputInteger setting: InputIntegerSetting, with newValue: Int, at index: IndexPath)
    nonisolated func didChange(selection setting: SelectionSetting, with newValue: Int, at index: IndexPath)
}
