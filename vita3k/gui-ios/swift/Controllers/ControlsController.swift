//
//  ControlsController.swift
//  Vion
//
//  Created by Jarrod Norwell on 19/12/2026.
//

enum PSVButton : Int32 {
    case cross = 0,
         circle = 1,
         square = 2,
         triangle = 3
    
    case select = 4,
         ps = 5,
         start = 6
    
    case l1 = 9,
         r1 = 10
    
    case l2 = -4
    case r2 = -5
    
    case up = 11,
         down = 12,
         left = 13,
         right = 14
    
    var int32: Int32 {
        rawValue
    }
}

class ControlsController : ScreenController {
    func press(button: PSVButton) {
        button_press(button.int32)
    }
    
    func release(button: PSVButton) {
        button_release(button.int32)
    }
}
