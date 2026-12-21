//
//  File.swift
//  AntiqueKit
//
//  Created by Jarrod Norwell on 19/12/2026.
//

import UIKit

public extension DefaultCells {
    @MainActor static var tapCellRegistration: UICollectionView.CellRegistration<UICollectionViewListCell, TapSetting> {
        UICollectionView.CellRegistration<UICollectionViewListCell, TapSetting> { cell, indexPath, itemIdentifier in
            if #available(iOS 18.0, *) {
                var backgroundConfiguration = UIBackgroundConfiguration.listCell()
                if itemIdentifier.style == .inverted {
                    backgroundConfiguration.backgroundColor = itemIdentifier.color
                }
                cell.backgroundConfiguration = backgroundConfiguration
            } else {
                if itemIdentifier.style == .inverted {
                    cell.backgroundColor = itemIdentifier.color
                }
            }
            
            var contentConfiguration = UIListContentConfiguration.cell()
            contentConfiguration.text = itemIdentifier.title
            contentConfiguration.textProperties.alignment = .center
            contentConfiguration.textProperties.font = .boldSystemFont(ofSize: contentConfiguration.textProperties.font.pointSize)
            contentConfiguration.textProperties.color = itemIdentifier.style == .inverted ? .white : itemIdentifier.color
            cell.contentConfiguration = contentConfiguration
        }
    }
}
