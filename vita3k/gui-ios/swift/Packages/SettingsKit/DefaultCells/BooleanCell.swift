//
//  BooleanCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 16/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var booleanCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, BooleanSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, BooleanSetting> { cell, indexPath, itemIdentifier in
            var contentConfiguration = if itemIdentifier.secondaryTitle == nil {
                UIListContentConfiguration.cell()
            } else {
                UIListContentConfiguration.subtitleCell()
            }
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.secondaryText = itemIdentifier.secondaryTitle
            cell.contentConfiguration = contentConfiguration
            
            let `switch` = UISwitch(frame: .zero, primaryAction: UIAction { action in
                guard let `switch` = action.sender as? UISwitch else {
                    return
                }
                
                UserDefaults.standard.set(`switch`.isOn, forKey: itemIdentifier.key)
                
                guard let delegate = itemIdentifier.delegate else {
                    return
                }
                
                delegate.didChange(boolean: itemIdentifier, with: `switch`.isOn, at: indexPath)
            })
            `switch`.isEnabled = itemIdentifier.enabled
            `switch`.isOn = itemIdentifier.value
            
            cell.accessories = [
                .customView(configuration: .init(customView: `switch`, placement: .trailing()))
            ]
        }
    }
}
