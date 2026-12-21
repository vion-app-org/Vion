//
//  EmptySpacerCell.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 17/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var emptySpacerCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, EmptySpacerSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, EmptySpacerSetting> { cell, indexPath, itemIdentifier in
            var background = UIBackgroundConfiguration.clear()
            background.backgroundColor = .clear
            cell.backgroundConfiguration = background
        }
    }
}
