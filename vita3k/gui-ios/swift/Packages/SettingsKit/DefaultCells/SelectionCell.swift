//
//  SelectionCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 16/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var selectionCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, SelectionSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, SelectionSetting> { cell, indexPath, itemIdentifier in
            var contentConfiguration = if itemIdentifier.secondaryTitle == nil {
                UIListContentConfiguration.cell()
            } else {
                UIListContentConfiguration.subtitleCell()
            }
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.secondaryText = itemIdentifier.secondaryTitle
            cell.contentConfiguration = contentConfiguration
            
            cell.accessories = [
                .label(text: itemIdentifier.values[itemIdentifier.value ?? 0].title),
                .popUpMenu(UIMenu(options: .singleSelection, children: itemIdentifier.values.map { value in
                    UIAction(title: value.title, state: itemIdentifier.value == value.index ? .on : .off) { action in
                        UserDefaults.standard.set(value.index, forKey: itemIdentifier.key)
                        
                        guard let delegate = itemIdentifier.delegate else {
                            return
                        }
                        
                        delegate.didChange(selection: itemIdentifier, with: value.index, at: indexPath)
                    }
                }))
            ]
        }
    }
}
