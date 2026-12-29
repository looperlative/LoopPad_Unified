/*
 * LP1 modgui behaviour: turn the eight monitored track state outputs into LEDs.
 *
 * This is the only route a control output port has into a modgui.  mod-ui calls
 * setOutputPortValue (modgui.js:522), which does nothing but triggerJS, so
 * without this file the monitoredOutputs in modgui.ttl would have no effect.
 *
 * Values are SPORT_TRACK_STATUS_* from include/loops.h, published unchanged by
 * run().  Do not copy the numbering from the LP3 plugin's javascript.js -- that
 * uses its own enumeration where 1 means Empty.
 *
 * All the LED does is carry a state class; the colour and the blink live in the
 * stylesheet.  There is no timer here on purpose: blinking with setInterval
 * would keep firing for every LP1 on the board whether or not anything is
 * recording, and CSS animation costs nothing when no element carries the class.
 */
function(event) {

    /* SPORT_TRACK_STATUS_* -> LED class.
     *
     * Colour says where the track is heading and blink says it is happening
     * now: red is a track being written from scratch, green is a track that is
     * or is about to be playing back.  Overdub and replace are deliberately
     * indistinguishable, as are bounce and record.
     */
    var STATE_CLASS = [
        'lp1-led-off',            /* 0 EMPTY         */
        'lp1-led-green',          /* 1 PLAYING       */
        'lp1-led-red',            /* 2 STOPPED       */
        'lp1-led-red lp1-blink',  /* 3 RECORDING     */
        'lp1-led-green lp1-blink',/* 4 OVERDUBBING   */
        'lp1-led-green lp1-blink',/* 5 REPLACING     */
        'lp1-led-red lp1-blink',  /* 6 BOUNCING      */
        'lp1-led-yellow',         /* 7 ARMED         */
        'lp1-led-green lp1-blink' /* 8 ENDINGRECORD  */
    ];

    var ALL_CLASSES = 'lp1-led-off lp1-led-green lp1-led-red lp1-led-yellow lp1-blink';

    function setTrackState(symbol, value) {
        var led = event.icon.find('.lp1-led[mod-port-symbol="' + symbol + '"]');
        if (led.length === 0)
            return;

        var idx = Math.round(value);
        if (!(idx >= 0 && idx < STATE_CLASS.length))
            idx = 0;

        /* Reassigning the same classes would restart the CSS animation on every
         * update, so leave a blinking LED alone while its state is unchanged.
         */
        var wanted = STATE_CLASS[idx];
        if (led.data('lp1state') === wanted)
            return;
        led.data('lp1state', wanted);

        led.removeClass(ALL_CLASSES).addClass(wanted);
    }

    function handleValueChange(symbol, value) {
        if (symbol.length === 12 &&
            symbol.slice(0, 5) === 'track' && symbol.slice(6) === '_state')
            setTrackState(symbol, value);
    }

    if (event.type == 'start') {
        for (var i in event.ports) {
            var port = event.ports[i];
            handleValueChange(port.symbol, port.value);
        }
        return;
    }

    if (event.type == 'change') {
        handleValueChange(event.symbol, event.value);
        return;
    }
}
