(* The OCaml reference of the differential test (tests/fv/rocq/diff.c, driver.ml): extracted as written, no overrides. *)
From Stdlib Require Extraction ExtrOcamlBasic.
From Stdlib Require Import ZArith.
From FV Require Import SatModel BackoffModel BucketModel MysqlModel GrpcModel GrpcFlowModel ColumnarModel PubSubModel OtelModel IoCoreModel.
Extraction "model.ml" sat_mul sat_add sat_mul3 sat_mla sat_grow snp_adv
  smpp_backoff jq_delay jq_jitter jq_backoff tb_refill tb_take tb_step
  mysql_lenenc_encode mysql_lenenc_decode mysql_pkt_split_sizes
  mysql_null_bitmap_len mysql_null_bit_byte mysql_null_bit_mask
  grpc_lpm_encode grpc_lpm_decode grpc_h2_hdr_encode grpc_h2_hdr_decode
  grpc_h2_window_add grpc_hpack_int_encode grpc_hpack_int_decode
  grpc_timeout_decode_ns grpc_timeout_encode_ms
  conn_credit_rx grpc_drain_next_step grpc_rst_step_flat
  arrow_align8 arrow_bitmap_bytes arrow_bitmap_byte arrow_bitmap_mask
  pq_zigzag_enc64 pq_zigzag_dec64 pq_varint_enc pq_varint_dec pq_rg_count
  mqtt_vbi_encode mqtt_vbi_decode mqtt_topic_match nats_subject_match
  otel_format_traceparent otel_parse_traceparent otel_sample_thresh otel_hist_bucket
  iobuf_consume iobuf_compact wq_advance pool_should_spawn_elastic.
