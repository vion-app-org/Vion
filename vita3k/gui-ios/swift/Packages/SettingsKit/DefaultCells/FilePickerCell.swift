//
//  FilePickerCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 18/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var filePickerCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, FilePickerSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, FilePickerSetting> { cell, indexPath, itemIdentifier in
            var contentConfiguration = UIListContentConfiguration.cell()
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.textProperties.alignment = .center
            contentConfiguration.textProperties.color = if itemIdentifier.enabled {
                itemIdentifier.color
            } else {
                .secondaryLabel
            }
            cell.contentConfiguration = contentConfiguration
        
            
            cell.accessories = [
                .checkmark(options: UICellAccessory.CheckmarkOptions(isHidden: itemIdentifier.value == nil))
            ]
        }
    }
}
