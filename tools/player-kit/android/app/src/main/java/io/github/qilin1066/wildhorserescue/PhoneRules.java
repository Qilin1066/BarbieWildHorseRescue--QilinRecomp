package io.github.qilin1066.wildhorserescue;

// What the game asks of the phone it runs on, decided without Android (PhoneRulesTest).
final class PhoneRules {
    private PhoneRules() {}
    // Whether the game has been told that it is in front. Another window can keep Android's focus while the player
    // plays (a handheld's floating panel, a chat bubble, the other half of a split screen): the game was then paused,
    // or took no control, for as long. A touch goes to the window it lands on, so one that arrives puts the game in
    // front again. (Keys and a controller go to the window that has the focus; where a device sends them here, they do too.) (Mario Kart Double Dash QilinRecomp's.)
    static final class Focus {
        private boolean told = true;
        void system(boolean has) { told = has; }
        // A touch or a press came: true if the game must be told that it is in front.
        boolean input() {
            if (told) return false;
            return told = true;
        }
    }
}
