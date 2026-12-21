//
//  SettingManager.swift
//  SettingsKit
//
//  Created by Jarrod Norwell on 15/12/2026.
//

public actor SettingsManager {
    public init() {}
    
    public func boolean(enabled: Bool = true, value: Bool, key: String, title: String, description: String? = nil, secondaryTitle: String? = nil, delegate: any SettingsDelegate? = nil) -> BooleanSetting {
        BooleanSetting(enabled: enabled, value: value, key: key, title: title, description: description, secondaryTitle: secondaryTitle, delegate: delegate)
    }
}
