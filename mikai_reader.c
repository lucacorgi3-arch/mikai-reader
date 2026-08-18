#include <furi.h>
#include <furi_hal.h>

#include <gui/gui.h>
#include <gui/view_port.h>

#include <toolbox/protocols/protocol_dict.h>

#include <lib/lfrfid/lfrfid_worker.h>
#include <lib/lfrfid/protocols/lfrfid_protocols.h>

typedef struct {
    ViewPort* view_port;
    Gui* gui;

    LFRFIDWorker* worker;
    ProtocolDict* protocol_dict;

    FuriString* protocol_name;
    FuriString* card_data;

    FuriMutex* mutex;

    bool running;
    bool card_found;
} MikaiReader;

static void mikai_reader_draw_callback(Canvas* canvas, void* context) {
    MikaiReader* app = context;

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_clear(canvas);

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "MIKAI READER");

    canvas_set_font(canvas, FontSecondary);

    if(!app->card_found) {
        canvas_draw_str(canvas, 2, 25, "RFID 125 kHz");
        canvas_draw_str(canvas, 2, 39, "Avvicina chiavetta...");
        canvas_draw_str(canvas, 2, 53, "READ ONLY");
    } else {
        canvas_draw_str(canvas, 2, 24, "CARD DETECTED");

        canvas_draw_str(
            canvas,
            2,
            36,
            furi_string_get_cstr(app->protocol_name));

        const char* text = furi_string_get_cstr(app->card_data);

        /*
         * Disegna il risultato su più righe.
         * Il buffer viene copiato localmente perché strtok modifica la stringa.
         */
        char buffer[128];
        snprintf(buffer, sizeof(buffer), "%s", text);

        char* line = buffer;
        uint8_t y = 48;

        while(line && *line && y <= 62) {
            char* next = strchr(line, '\n');

            if(next) {
                *next = '\0';
            }

            canvas_draw_str(canvas, 2, y, line);

            y += 9;

            if(!next) {
                break;
            }

            line = next + 1;
        }

        canvas_draw_str(canvas, 48, 63, "BACK");
    }

    furi_mutex_release(app->mutex);
}

static void mikai_reader_input_callback(InputEvent* event, void* context) {
    MikaiReader* app = context;

    if(event->type == InputTypeShort && event->key == InputKeyBack) {
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->running = false;
        furi_mutex_release(app->mutex);
    }
}

static void mikai_reader_rfid_callback(
    LFRFIDWorkerReadResult result,
    ProtocolId protocol,
    void* context) {

    MikaiReader* app = context;

    if(result != LFRFIDWorkerReadDone) {
        return;
    }

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    /*
     * Recuperiamo esclusivamente le informazioni decodificate
     * dal protocollo. Nessuna scrittura viene effettuata.
     */
    const char* name =
        protocol_dict_get_name(app->protocol_dict, protocol);

    if(name) {
        furi_string_set_str(app->protocol_name, name);
    } else {
        furi_string_set_str(app->protocol_name, "Unknown");
    }

    furi_string_reset(app->card_data);

    /*
     * Renderizza i dati decodificati della chiavetta.
     * Questa è una funzione di sola lettura.
     */
    protocol_dict_render_brief_data(
        app->protocol_dict,
        app->card_data,
        protocol);

    app->card_found = true;

    furi_mutex_release(app->mutex);

    view_port_update(app->view_port);
}

int32_t mikai_reader_app(void* p) {
    UNUSED(p);

    MikaiReader* app = malloc(sizeof(MikaiReader));

    app->view_port = view_port_alloc();
    app->gui = furi_record_open(RECORD_GUI);

    app->protocol_name = furi_string_alloc();
    app->card_data = furi_string_alloc();

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);

    app->running = true;
    app->card_found = false;

    /*
     * Carichiamo tutti i protocolli RFID supportati
     * dal firmware.
     */
    app->protocol_dict =
        protocol_dict_alloc(lfrfid_protocols, LFRFIDProtocolMax);

    if(!app->protocol_dict) {
        furi_string_free(app->protocol_name);
        furi_string_free(app->card_data);
        furi_mutex_free(app->mutex);
        view_port_free(app->view_port);
        furi_record_close(RECORD_GUI);
        free(app);
        return -1;
    }

    /*
     * Worker RFID.
     */
    app->worker = lfrfid_worker_alloc(app->protocol_dict);

    if(!app->worker) {
        protocol_dict_free(app->protocol_dict);

        furi_string_free(app->protocol_name);
        furi_string_free(app->card_data);

        furi_mutex_free(app->mutex);

        view_port_free(app->view_port);
        furi_record_close(RECORD_GUI);

        free(app);
        return -1;
    }

    view_port_draw_callback_set(
        app->view_port,
        mikai_reader_draw_callback,
        app);

    view_port_input_callback_set(
        app->view_port,
        mikai_reader_input_callback,
        app);

    gui_add_view_port(
        app->gui,
        app->view_port,
        GuiLayerFullscreen);

    /*
     * Avvia il thread hardware RFID.
     */
    lfrfid_worker_start_thread(app->worker);

    /*
     * MODALITÀ ESCLUSIVAMENTE READ.
     *
     * Non chiamiamo:
     *   lfrfid_worker_write_start()
     *   lfrfid_worker_emulate_start()
     *   lfrfid_worker_emulate_raw_start()
     */
    lfrfid_worker_read_start(
        app->worker,
        LFRFIDWorkerReadTypeAuto,
        mikai_reader_rfid_callback,
        app);

    view_port_update(app->view_port);

    /*
     * Main loop.
     */
    while(true) {
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        bool running = app->running;
        furi_mutex_release(app->mutex);

        if(!running) {
            break;
        }

        furi_delay_ms(100);
    }

    /*
     * Arrestiamo completamente la modalità RFID
     * prima di liberare le risorse.
     */
    lfrfid_worker_stop(app->worker);
    lfrfid_worker_stop_thread(app->worker);
    lfrfid_worker_free(app->worker);

    protocol_dict_free(app->protocol_dict);

    gui_remove_view_port(app->gui, app->view_port);

    view_port_free(app->view_port);

    furi_record_close(RECORD_GUI);

    furi_string_free(app->protocol_name);
    furi_string_free(app->card_data);

    furi_mutex_free(app->mutex);

    free(app);

    return 0;
}
