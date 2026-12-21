//
//  InputDoubleCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 16/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var inputDoubleCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, InputDoubleSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, InputDoubleSetting> { cell, indexPath, itemIdentifier in
            var contentConfiguration = if itemIdentifier.secondaryTitle == nil {
                UIListContentConfiguration.cell()
            } else {
                UIListContentConfiguration.subtitleCell()
            }
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.secondaryText = itemIdentifier.secondaryTitle
            cell.contentConfiguration = contentConfiguration
            
            let formatter = NumberFormatter()
            formatter.numberStyle = .decimal
            
            cell.accessories = [
                .label(text: formatter.string(from: NSNumber(floatLiteral: itemIdentifier.value)) ?? "NaN"),
                .disclosureIndicator()
            ]
        }
    }
}
