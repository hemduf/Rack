// Create Core modules and place them in the Nodal view.

void main() {
    auto audio = rack.addModule("Core:AudioInterface2");
    auto notes = rack.addModule("Core:Notes");
    audio.setNodalPos(0, 0);
    notes.setNodalPos(0, 180);
    rack.fitView();
    println("Created " + audio.fullName + " (#" + audio.id + ") and " + notes.fullName + " (#" + notes.id + ")");
}
