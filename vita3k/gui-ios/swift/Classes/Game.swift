//
//  Game.swift
//  Vion
//
//  Created by Jarrod Norwell on 7/5/2026.
//

import Foundation

struct Game : Comparable & Hashable & Sendable {
    let id = UUID()
    
    let appVersion: String
    let category: String
    let contentIdentifier: String
    let additionalContent: String
    let savedata: String
    let parentalLevel: String
    let stitle: String
    let title: String
    let titleIdentifier: String
    let path: String
    let iconPath: String
    
    func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
    
    static func < (lhs: borrowing Game, rhs: borrowing Game) -> Bool {
        lhs.title.localizedCaseInsensitiveCompare(rhs.title) == .orderedAscending
    }
    
    static func == (lhs: Game, rhs: Game) -> Bool {
        lhs.id == rhs.id
    }
}

enum LibrarySection : Hashable & Sendable {
    case game(Game)
}

/*
import Foundation

class Game : BaseGame, Comparable, @unchecked Sendable {
    var details: GameDetails

    init(applicationEntry: ApplicationEntry) {
        details = GameDetails(applicationEntry)
        super.init()
    }

    required init(from decoder: any Decoder) throws {
        fatalError("init(from:) has not been implemented")
    }
    
    static func < (lhs: Game, rhs: Game) -> Bool {
        lhs.details.title.localizedCaseInsensitiveCompare(rhs.details.title) == .orderedAscending
    }
}
*/
