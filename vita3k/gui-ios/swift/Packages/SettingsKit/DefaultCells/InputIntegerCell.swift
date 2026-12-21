//
//  InputIntegerCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 16/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var inputIntegerCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, InputIntegerSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, InputIntegerSetting> { cell, indexPath, itemIdentifier in
            var contentConfiguration = if itemIdentifier.secondaryTitle == nil {
                UIListContentConfiguration.cell()
            } else {
                UIListContentConfiguration.subtitleCell()
            }
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.secondaryText = itemIdentifier.secondaryTitle
            cell.contentConfiguration = contentConfiguration
            
            let formatter = NumberFormatter()
            formatter.numberStyle = .none
            
            cell.accessories = [
                .label(text: formatter.string(from: NSNumber(integerLiteral: itemIdentifier.value)) ?? "NaN"),
                .disclosureIndicator()
            ]
        }
    }
}
